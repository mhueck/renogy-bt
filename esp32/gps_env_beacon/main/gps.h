/*
 * GPS receiver task (ATGM336H or other NMEA 0183 module on a UART).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    int rx_gpio;   /* ESP32 pin that receives the NMEA data (connect to the TX pin of the module) */
    int tx_gpio;   /* ESP32 pin to the RX pin of the module, or -1. The firmware sends no data. */
    uint32_t baud; /* First baud rate to try. The task tries other rates if it receives no valid sentences. */
} gps_config_t;

typedef struct {
    bool link;           /* A valid NMEA sentence arrived in the last 5 s */
    bool fix;            /* A valid position arrived in the last 3 s */
    int32_t lat_e7;      /* Degrees x 1e7, only if fix */
    int32_t lon_e7;      /* Degrees x 1e7, only if fix */
    uint32_t speed_kmh_x100;
    bool has_altitude;
    int32_t altitude_dm; /* Only if has_altitude */
    uint8_t satellites;  /* Satellites in use, only if link */
    uint32_t recoveries; /* UART restarts and baud rate changes since boot */
} gps_snapshot_t;

/** Start the GPS task. The task subscribes to the task watchdog. */
esp_err_t gps_start(const gps_config_t *cfg);

/** Copy the current GPS data. The function applies the freshness limits. */
void gps_get(gps_snapshot_t *out);
