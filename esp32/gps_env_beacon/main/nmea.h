/*
 * Minimal NMEA 0183 parser for RMC and GGA sentences. It accepts all talker IDs ($GP, $GN, $BD, $GB, $GL).
 *
 * This module has no ESP-IDF dependency. The host unit tests compile it with gcc.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NMEA_MAX_SENTENCE 100

typedef enum {
    NMEA_OTHER = 0,
    NMEA_RMC,
    NMEA_GGA,
} nmea_kind_t;

typedef struct {
    bool valid;              /* Status 'A' and mode not 'N' */
    int32_t lat_e7;          /* Degrees x 1e7, south is negative */
    int32_t lon_e7;          /* Degrees x 1e7, west is negative */
    uint32_t speed_kmh_x100; /* Speed over ground, km/h x 100 */
} nmea_rmc_t;

typedef struct {
    uint8_t quality;    /* 0 = no fix */
    uint8_t satellites; /* Satellites in use */
    bool has_altitude;
    int32_t altitude_dm; /* Altitude above mean sea level, decimeters */
} nmea_gga_t;

/** Returns true if `s` is "$...*HH" and HH is the XOR checksum of the characters between '$' and '*'. */
bool nmea_checksum_ok(const char *s);

/** Returns the sentence kind from the 3 characters after the talker ID. */
nmea_kind_t nmea_kind(const char *s);

/** Parse an RMC sentence. Returns false if the sentence is malformed. A sentence without a fix returns true. */
bool nmea_parse_rmc(const char *s, nmea_rmc_t *out);

/** Parse a GGA sentence. Returns false if the sentence is malformed. */
bool nmea_parse_gga(const char *s, nmea_gga_t *out);

/**
 * Parse a decimal number into a fixed-point integer with `decimals` digits after the point.
 * The function rounds additional digits half up. Returns false for an empty or malformed value.
 */
bool nmea_parse_fixed(const char *s, int decimals, int64_t *out);

/** Parse "ddmm.mmmm" or "dddmm.mmmm" with its hemisphere letter into degrees x 1e7. */
bool nmea_parse_coord(const char *value, const char *hemisphere, bool is_longitude, int32_t *out_e7);

#ifdef __cplusplus
}
#endif
