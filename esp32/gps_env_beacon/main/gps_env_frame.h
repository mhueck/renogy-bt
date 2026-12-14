/*
 * Frame type 0x01: GPS position and environment. BLE_ADVERTISEMENT_SPEC.md gives the layout.
 *
 * This module has no ESP-IDF dependency. The host unit tests compile it with gcc.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vb_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GEB_FRAME_LEN 24u

#define GEB_FLAG_FIX 0x01u      /* Latitude, longitude and speed are valid */
#define GEB_FLAG_ENV 0x02u      /* Temperature, humidity and pressure are valid */
#define GEB_FLAG_GPS_LINK 0x04u /* The GPS module sends valid NMEA sentences. Satellites is valid. */
#define GEB_FLAG_ALT 0x08u      /* Altitude is valid. Only set together with GEB_FLAG_FIX. */

typedef struct {
    bool fix;
    bool env;
    bool gps_link;
    int32_t lat_e7;
    int32_t lon_e7;
    uint32_t speed_kmh_x100;
    bool has_altitude; /* A GGA sentence with a fix gave the altitude */
    int32_t altitude_m;
    uint8_t satellites;
    float temperature_c;
    float humidity_pct;
    float pressure_pa;
} gps_env_values_t;

/** Encode a type 0x01 frame. Returns GEB_FRAME_LEN, or 0 if `cap` is too small. Out-of-range values saturate. */
size_t gps_env_frame_build(uint8_t *out, size_t cap, uint8_t seq, const gps_env_values_t *v);

#ifdef __cplusplus
}
#endif
