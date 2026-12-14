/*
 * Environment sensor task (BME680).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "bme680.h"
#include "esp_err.h"

typedef struct {
    bme680_config_t sensor;
    uint32_t period_ms;
    float temperature_offset_c; /* Added to each temperature value */
} env_config_t;

typedef struct {
    bool valid; /* A plausible value arrived in the last 10 s */
    float temperature_c;
    float humidity_pct;
    float pressure_pa;
    uint32_t recoveries; /* Bus and sensor restarts since boot */
} env_snapshot_t;

/** Start the sensor task. The task subscribes to the task watchdog. */
esp_err_t env_start(const env_config_t *cfg);

/** Copy the current values. The function applies the freshness limit. */
void env_get(env_snapshot_t *out);
