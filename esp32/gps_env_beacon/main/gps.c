#include "gps.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nmea.h"

static const char *TAG = "gps";

#define GPS_UART UART_NUM_1
#define GPS_RX_BUF_LEN 1024
#define GPS_READ_TIMEOUT_MS 100

/* Freshness limits. The module sends one RMC and one GGA sentence each second. */
#define FIX_MAX_AGE_US (3 * 1000000LL)
#define LINK_MAX_AGE_US (5 * 1000000LL)
/* If bytes arrive but no valid sentence, the baud rate is possibly incorrect. Try the next rate after this time. */
#define BAUD_TRY_US (3 * 1000000LL)
/* If no bytes arrive for this time, open the UART again. The interval doubles to a maximum of 60 s. */
#define SILENCE_REOPEN_MIN_US (5 * 1000000LL)
#define SILENCE_REOPEN_MAX_US (60 * 1000000LL)

static const uint32_t k_bauds[] = {9600, 115200, 38400, 57600, 19200, 4800};
#define BAUD_COUNT (sizeof(k_bauds) / sizeof(k_bauds[0]))

typedef struct {
    int64_t sentence_us; /* Time of the last valid sentence */
    int64_t fix_us;      /* Time of the last RMC with a valid position */
    int64_t alt_us;      /* Time of the last GGA with an altitude */
    int32_t lat_e7;
    int32_t lon_e7;
    uint32_t speed_kmh_x100;
    int32_t altitude_dm;
    uint8_t satellites;
    uint32_t recoveries;
} gps_shared_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static gps_shared_t s_shared;
static gps_config_t s_cfg;

static void uart_close(void)
{
    if (uart_is_driver_installed(GPS_UART)) {
        (void)uart_driver_delete(GPS_UART);
    }
}

static esp_err_t uart_open(uint32_t baud)
{
    /* A previous open can have installed the driver and then stopped with an error. */
    uart_close();
    const uart_config_t cfg = {
        .baud_rate = (int)baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_driver_install(GPS_UART, GPS_RX_BUF_LEN, 0, 0, NULL, 0);
    if (err == ESP_OK) {
        err = uart_param_config(GPS_UART, &cfg);
    }
    if (err == ESP_OK) {
        err = uart_set_pin(GPS_UART, s_cfg.tx_gpio >= 0 ? s_cfg.tx_gpio : UART_PIN_NO_CHANGE, s_cfg.rx_gpio,
                           UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }
    if (err == ESP_OK) {
        /* A pull-up keeps the line idle if the module is not connected. */
        (void)gpio_set_pull_mode(s_cfg.rx_gpio, GPIO_PULLUP_ONLY);
        (void)uart_flush_input(GPS_UART);
        ESP_LOGI(TAG, "UART%d open at %lu baud, RX GPIO %d", GPS_UART, (unsigned long)baud, s_cfg.rx_gpio);
    } else {
        ESP_LOGE(TAG, "UART open at %lu baud: %s", (unsigned long)baud, esp_err_to_name(err));
    }
    return err;
}

static void count_recovery(void)
{
    portENTER_CRITICAL(&s_lock);
    s_shared.recoveries++;
    portEXIT_CRITICAL(&s_lock);
}

static void handle_sentence(const char *line, int64_t now)
{
    if (!nmea_checksum_ok(line)) {
        return;
    }
    switch (nmea_kind(line)) {
    case NMEA_RMC: {
        nmea_rmc_t rmc;
        if (!nmea_parse_rmc(line, &rmc)) {
            return;
        }
        portENTER_CRITICAL(&s_lock);
        s_shared.sentence_us = now;
        if (rmc.valid) {
            s_shared.fix_us = now;
            s_shared.lat_e7 = rmc.lat_e7;
            s_shared.lon_e7 = rmc.lon_e7;
            s_shared.speed_kmh_x100 = rmc.speed_kmh_x100;
        } else {
            /* The module reports that the fix is lost. Do not wait for the freshness limit. */
            s_shared.fix_us = 0;
        }
        portEXIT_CRITICAL(&s_lock);
        break;
    }
    case NMEA_GGA: {
        nmea_gga_t gga;
        if (!nmea_parse_gga(line, &gga)) {
            return;
        }
        portENTER_CRITICAL(&s_lock);
        s_shared.sentence_us = now;
        s_shared.satellites = gga.satellites;
        if (gga.has_altitude) {
            s_shared.alt_us = now;
            s_shared.altitude_dm = gga.altitude_dm;
        }
        portEXIT_CRITICAL(&s_lock);
        break;
    }
    default:
        /* A valid sentence of a different type also shows that the link operates. */
        portENTER_CRITICAL(&s_lock);
        s_shared.sentence_us = now;
        portEXIT_CRITICAL(&s_lock);
        break;
    }
}

static void gps_task(void *arg)
{
    (void)arg;
    if (esp_task_wdt_add(NULL) != ESP_OK) {
        ESP_LOGE(TAG, "task watchdog subscription failed");
    }

    size_t baud_idx = 0;
    for (size_t i = 0; i < BAUD_COUNT; i++) {
        if (k_bauds[i] == s_cfg.baud) {
            baud_idx = i;
        }
    }
    uint32_t baud = s_cfg.baud;
    bool uart_ok = (uart_open(baud) == ESP_OK);

    char line[NMEA_MAX_SENTENCE + 1];
    size_t line_len = 0;
    bool line_active = false;
    uint8_t buf[128];

    int64_t now = esp_timer_get_time();
    int64_t last_byte_us = now;
    int64_t last_action_us = now;
    int64_t last_sentence_us = now; /* Give the module time to start after power-on */
    int64_t reopen_us = SILENCE_REOPEN_MIN_US;

    for (;;) {
        esp_task_wdt_reset();

        if (!uart_ok) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            uart_ok = (uart_open(baud) == ESP_OK);
            count_recovery();
            last_action_us = esp_timer_get_time();
            continue;
        }

        int n = uart_read_bytes(GPS_UART, buf, sizeof(buf), pdMS_TO_TICKS(GPS_READ_TIMEOUT_MS));
        if (n < 0) {
            ESP_LOGW(TAG, "uart_read_bytes error, open the UART again");
            uart_close();
            uart_ok = false;
            continue;
        }

        now = esp_timer_get_time();
        if (n > 0) {
            last_byte_us = now;
        }
        for (int i = 0; i < n; i++) {
            const char c = (char)buf[i];
            if (c == '$') {
                line_active = true;
                line_len = 0;
                line[line_len++] = c;
            } else if (c == '\r' || c == '\n') {
                if (line_active && line_len > 0) {
                    line[line_len] = '\0';
                    handle_sentence(line, now);
                }
                line_active = false;
                line_len = 0;
            } else if (line_active) {
                if (line_len < NMEA_MAX_SENTENCE) {
                    line[line_len++] = c;
                } else {
                    line_active = false; /* Too long: not NMEA. Wait for the next '$'. */
                    line_len = 0;
                }
            }
        }

        portENTER_CRITICAL(&s_lock);
        if (s_shared.sentence_us > last_sentence_us) {
            last_sentence_us = s_shared.sentence_us;
        }
        portEXIT_CRITICAL(&s_lock);

        if (now - last_sentence_us < LINK_MAX_AGE_US) {
            reopen_us = SILENCE_REOPEN_MIN_US;
            continue;
        }

        if (now - last_byte_us >= SILENCE_REOPEN_MIN_US) {
            /* No bytes: the module has no power, a wire is loose, or the UART stopped. Open it again.
             * The interval doubles each time to a maximum of 60 s. */
            if (now - last_action_us >= reopen_us) {
                ESP_LOGW(TAG, "no data from the GPS module for %lld s, open the UART again",
                         (long long)((now - last_byte_us) / 1000000LL));
                uart_close();
                uart_ok = (uart_open(baud) == ESP_OK);
                count_recovery();
                last_action_us = now;
                reopen_us = reopen_us * 2 > SILENCE_REOPEN_MAX_US ? SILENCE_REOPEN_MAX_US : reopen_us * 2;
            }
        } else if (now - last_action_us >= BAUD_TRY_US) {
            /* Bytes arrive, but no valid sentence: the baud rate is possibly incorrect. */
            baud_idx = (baud_idx + 1) % BAUD_COUNT;
            baud = k_bauds[baud_idx];
            ESP_LOGW(TAG, "no valid NMEA sentence, try %lu baud", (unsigned long)baud);
            uart_close();
            uart_ok = (uart_open(baud) == ESP_OK);
            count_recovery();
            last_action_us = now;
            line_active = false;
            line_len = 0;
        }
    }
}

esp_err_t gps_start(const gps_config_t *cfg)
{
    s_cfg = *cfg;
    memset(&s_shared, 0, sizeof(s_shared));
    BaseType_t ok = xTaskCreate(gps_task, "gps", 4096, NULL, 5, NULL);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void gps_get(gps_snapshot_t *out)
{
    const int64_t now = esp_timer_get_time();
    gps_shared_t s;
    portENTER_CRITICAL(&s_lock);
    s = s_shared;
    portEXIT_CRITICAL(&s_lock);

    memset(out, 0, sizeof(*out));
    out->recoveries = s.recoveries;
    out->link = s.sentence_us > 0 && (now - s.sentence_us) < LINK_MAX_AGE_US;
    if (!out->link) {
        return;
    }
    out->satellites = s.satellites;
    out->fix = s.fix_us > 0 && (now - s.fix_us) < FIX_MAX_AGE_US;
    if (out->fix) {
        out->lat_e7 = s.lat_e7;
        out->lon_e7 = s.lon_e7;
        out->speed_kmh_x100 = s.speed_kmh_x100;
        out->has_altitude = s.alt_us > 0 && (now - s.alt_us) < FIX_MAX_AGE_US;
        out->altitude_dm = s.altitude_dm;
    }
}
