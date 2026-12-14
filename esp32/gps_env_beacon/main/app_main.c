/*
 * GPS and environment beacon: reads an ATGM336H (NMEA on UART) and a BME680 (I2C), and broadcasts the values
 * in non-connectable BLE advertisements. BLE_ADVERTISEMENT_SPEC.md in the repository root gives the format.
 *
 * Fail-safes:
 *   - Task watchdog (10 s, reset on timeout) for the GPS task, the sensor task and this task. The IDLE task is
 *     also monitored. The interrupt watchdog and the brownout detector are on (sdkconfig.defaults).
 *   - Each subsystem recovers alone: the GPS task opens the UART again and finds the baud rate, the sensor task
 *     restarts the I2C bus. The advertisement shows each value as not valid when its data is too old.
 *   - Each refresh sends an HCI command to the BLE controller. If the controller does not accept the data for
 *     30 s, the firmware restarts the chip. A restart takes less than 1 s, and the GPS module keeps its fix.
 */
#include <inttypes.h>

#include "env.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gps.h"
#include "gps_env_frame.h"
#include "sdkconfig.h"
#include "vb_adv.h"
#include "vb_diag.h"
#include "vb_frame.h"

static const char *TAG = "beacon";

/* Increment this value for each firmware release. The status frame sends it. */
#define FW_VERSION 1

#define ADV_STALL_RESTART_US (30 * 1000000LL)
#define LOG_EVERY_US (30 * 1000000LL)

static void build_status(uint8_t *frame, size_t *len, uint8_t seq, const gps_snapshot_t *g, const env_snapshot_t *e)
{
    vb_status_t st = {0};
    vb_diag_fill_status(&st);
    st.fw_version = FW_VERSION;
    st.ble_recoveries = vb_sat_u8(vb_adv_recoveries());
    st.sensor_recoveries[0] = vb_sat_u8(g->recoveries);
    st.sensor_recoveries[1] = vb_sat_u8(e->recoveries);
    st.primary_type = VB_TYPE_GPS_ENV;
    *len = vb_frame_build_status(frame, VB_FRAME_MAX_LEN, seq, &st);
}

static void build_data(uint8_t *frame, size_t *len, uint8_t seq, const gps_snapshot_t *g, const env_snapshot_t *e)
{
    const int32_t dm = g->altitude_dm;
    const gps_env_values_t v = {
        .fix = g->fix,
        .env = e->valid,
        .gps_link = g->link,
        .lat_e7 = g->lat_e7,
        .lon_e7 = g->lon_e7,
        .speed_kmh_x100 = g->speed_kmh_x100,
        .has_altitude = g->has_altitude,
        .altitude_m = g->has_altitude ? (dm >= 0 ? dm + 5 : dm - 5) / 10 : 0,
        .satellites = g->satellites,
        .temperature_c = e->temperature_c,
        .humidity_pct = e->humidity_pct,
        .pressure_pa = e->pressure_pa,
    };
    *len = gps_env_frame_build(frame, VB_FRAME_MAX_LEN, seq, &v);
}

void app_main(void)
{
    vb_diag_init();
    vb_status_t boot = {0};
    vb_diag_fill_status(&boot);
    ESP_LOGI(TAG, "firmware %d, boot %u, last reset: %s (wdt %u, panic %u, brownout %u, sw %u)", FW_VERSION,
             boot.boot_count, vb_diag_reset_name(boot.reset_code), boot.wdt_resets, boot.panic_resets,
             boot.brownout_resets, boot.sw_resets);

    const gps_config_t gps_cfg = {
        .rx_gpio = CONFIG_GEB_GPS_RX_GPIO,
        .tx_gpio = CONFIG_GEB_GPS_TX_GPIO,
        .baud = CONFIG_GEB_GPS_BAUD,
    };
    const env_config_t env_cfg = {
        .sensor =
            {
                .sda_gpio = CONFIG_GEB_I2C_SDA_GPIO,
                .scl_gpio = CONFIG_GEB_I2C_SCL_GPIO,
#ifdef CONFIG_GEB_I2C_INTERNAL_PULLUPS
                .internal_pullups = true,
#else
                .internal_pullups = false,
#endif
            },
        .period_ms = CONFIG_GEB_ENV_PERIOD_MS,
        .temperature_offset_c = (float)CONFIG_GEB_TEMP_OFFSET_CENTI / 100.0f,
    };
    if (gps_start(&gps_cfg) != ESP_OK || env_start(&env_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "task start failed, restart");
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    }

    if (vb_adv_init(CONFIG_GEB_ADV_INTERVAL_MS) != ESP_OK) {
        ESP_LOGE(TAG, "BLE start failed, restart");
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_restart();
    }

    if (esp_task_wdt_add(NULL) != ESP_OK) {
        ESP_LOGE(TAG, "task watchdog subscription failed");
    }

    uint8_t seq = 0;
    uint32_t cycle = 0;
    int64_t last_ok_us = esp_timer_get_time();
    int64_t last_log_us = 0;
    bool adv_ok = false;
    TickType_t wake = xTaskGetTickCount();

    for (;;) {
        esp_task_wdt_reset();

        gps_snapshot_t g;
        env_snapshot_t e;
        gps_get(&g);
        env_get(&e);

        /* A status frame replaces one data frame: the first time 2 cycles after boot, then each N cycles. */
        const bool status_turn = (cycle == 2) || (cycle > 0 && cycle % CONFIG_GEB_STATUS_EVERY == 0);
        uint8_t frame[VB_FRAME_MAX_LEN];
        size_t len = 0;
        if (status_turn) {
            build_status(frame, &len, seq, &g, &e);
        } else {
            build_data(frame, &len, seq, &g, &e);
        }
        seq++;

        const int64_t now = esp_timer_get_time();
        const esp_err_t err = vb_adv_set_frame(frame, len);
        if (err == ESP_OK) {
            last_ok_us = now;
            if (!adv_ok) {
                ESP_LOGI(TAG, "advertising");
            }
            adv_ok = true;
        } else {
            if (adv_ok) {
                ESP_LOGW(TAG, "advertising update failed: %s", esp_err_to_name(err));
            }
            adv_ok = false;
            if (now - last_ok_us > ADV_STALL_RESTART_US) {
                ESP_LOGE(TAG, "advertising did not update for %lld s, restart",
                         (long long)((now - last_ok_us) / 1000000LL));
                vTaskDelay(pdMS_TO_TICKS(100));
                esp_restart();
            }
        }

        if (now - last_log_us >= LOG_EVERY_US) {
            last_log_us = now;
            ESP_LOGI(TAG,
                     "gps link=%d fix=%d sats=%u lat=%.6f lon=%.6f speed=%.1f km/h | env valid=%d T=%.2f C "
                     "H=%.1f %% P=%.1f hPa | recoveries gps=%" PRIu32 " env=%" PRIu32 " ble=%" PRIu32,
                     g.link, g.fix, g.satellites, g.lat_e7 / 1e7, g.lon_e7 / 1e7, g.speed_kmh_x100 / 100.0, e.valid,
                     e.temperature_c, e.humidity_pct, e.pressure_pa / 100.0f, g.recoveries, e.recoveries,
                     vb_adv_recoveries());
        }

        cycle++;
        xTaskDelayUntil(&wake, pdMS_TO_TICKS(CONFIG_GEB_REFRESH_MS));
    }
}
