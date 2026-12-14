#include "env.h"

#include <string.h>

#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "env";

#define VALUE_MAX_AGE_US (10 * 1000000LL)
#define FAILURES_BEFORE_RESTART 3
#define OPEN_BACKOFF_MIN_MS 1000u
#define OPEN_BACKOFF_MAX_MS 30000u

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static env_config_t s_cfg;
static int64_t s_time_us;
static bme680_values_t s_values;
static uint32_t s_recoveries;

/* Sleep, but feed the task watchdog each second. The open backoff is longer than the watchdog timeout. */
static void wdt_sleep_ms(uint32_t ms)
{
    while (ms > 0) {
        const uint32_t step = ms > 1000u ? 1000u : ms;
        vTaskDelay(pdMS_TO_TICKS(step));
        esp_task_wdt_reset();
        ms -= step;
    }
}

static bool plausible(const bme680_values_t *v)
{
    return v->temperature_c > -40.0f && v->temperature_c < 85.0f && v->humidity_pct >= 0.0f &&
           v->humidity_pct <= 100.0f && v->pressure_pa > 30000.0f && v->pressure_pa < 110000.0f;
}

static void count_recovery(void)
{
    portENTER_CRITICAL(&s_lock);
    s_recoveries++;
    portEXIT_CRITICAL(&s_lock);
}

static void env_task(void *arg)
{
    (void)arg;
    if (esp_task_wdt_add(NULL) != ESP_OK) {
        ESP_LOGE(TAG, "task watchdog subscription failed");
    }

    bme680_t dev;
    memset(&dev, 0, sizeof(dev));
    bool open = false;
    int failures = 0;
    uint32_t backoff_ms = OPEN_BACKOFF_MIN_MS;
    uint32_t open_attempts = 0;

    for (;;) {
        esp_task_wdt_reset();

        if (!open) {
            const esp_err_t err = bme680_open(&s_cfg.sensor, &dev);
            if (err != ESP_OK) {
                /* Log the first attempts, then one time each minute approximately. */
                if (open_attempts < 3 || backoff_ms == OPEN_BACKOFF_MAX_MS) {
                    ESP_LOGW(TAG, "BME680 not available (%s), SDA %d SCL %d", esp_err_to_name(err),
                             s_cfg.sensor.sda_gpio, s_cfg.sensor.scl_gpio);
                }
                open_attempts++;
                wdt_sleep_ms(backoff_ms);
                backoff_ms = backoff_ms * 2 > OPEN_BACKOFF_MAX_MS ? OPEN_BACKOFF_MAX_MS : backoff_ms * 2;
                continue;
            }
            open = true;
            failures = 0;
            backoff_ms = OPEN_BACKOFF_MIN_MS;
        }

        bme680_values_t v;
        const esp_err_t err = bme680_read(&dev, &v);
        if (err == ESP_OK) {
            v.temperature_c += s_cfg.temperature_offset_c;
        }
        if (err == ESP_OK && plausible(&v)) {
            failures = 0;
            const int64_t now = esp_timer_get_time();
            portENTER_CRITICAL(&s_lock);
            s_values = v;
            s_time_us = now;
            portEXIT_CRITICAL(&s_lock);
        } else {
            failures++;
            ESP_LOGW(TAG, "measurement %s (%d of %d)", err == ESP_OK ? "not plausible" : esp_err_to_name(err),
                     failures, FAILURES_BEFORE_RESTART);
            if (failures >= FAILURES_BEFORE_RESTART) {
                /* Release the bus and the device. The next open clears the bus and resets the sensor. */
                bme680_close(&dev);
                open = false;
                count_recovery();
            }
        }
        wdt_sleep_ms(s_cfg.period_ms);
    }
}

esp_err_t env_start(const env_config_t *cfg)
{
    s_cfg = *cfg;
    BaseType_t ok = xTaskCreate(env_task, "env", 4096, NULL, 4, NULL);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void env_get(env_snapshot_t *out)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    const int64_t t = s_time_us;
    const bme680_values_t v = s_values;
    const uint32_t rec = s_recoveries;
    portEXIT_CRITICAL(&s_lock);

    memset(out, 0, sizeof(*out));
    out->recoveries = rec;
    out->valid = t > 0 && (now - t) < VALUE_MAX_AGE_US;
    if (out->valid) {
        out->temperature_c = v.temperature_c;
        out->humidity_pct = v.humidity_pct;
        out->pressure_pa = v.pressure_pa;
    }
}
