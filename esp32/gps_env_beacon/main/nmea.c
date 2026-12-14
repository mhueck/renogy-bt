#include "nmea.h"

#include <string.h>

#define NMEA_MAX_FIELDS 24

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

bool nmea_checksum_ok(const char *s)
{
    if (s == NULL || s[0] != '$') {
        return false;
    }
    uint8_t sum = 0;
    const char *p = s + 1;
    for (; *p != '\0' && *p != '*'; p++) {
        sum ^= (uint8_t)*p;
    }
    if (*p != '*') {
        return false;
    }
    const int hi = hex_value(p[1]);
    const int lo = hi < 0 ? -1 : hex_value(p[2]);
    if (lo < 0) {
        return false;
    }
    /* Ignore white space after the checksum, but not other characters. */
    for (const char *q = p + 3; *q != '\0'; q++) {
        if (*q != ' ' && *q != '\r' && *q != '\n') {
            return false;
        }
    }
    return sum == (uint8_t)((hi << 4) | lo);
}

nmea_kind_t nmea_kind(const char *s)
{
    if (s == NULL || s[0] != '$' || strlen(s) < 6) {
        return NMEA_OTHER;
    }
    /* "$GNRMC": the talker ID uses 2 characters, the sentence type uses the 3 characters that follow. */
    if (strncmp(s + 3, "RMC", 3) == 0) {
        return NMEA_RMC;
    }
    if (strncmp(s + 3, "GGA", 3) == 0) {
        return NMEA_GGA;
    }
    return NMEA_OTHER;
}

/* Copy the sentence without the checksum, then put the start of each comma-separated field into `fields`. */
static int split_fields(const char *s, char *buf, size_t buf_len, char **fields, int max_fields)
{
    size_t n = 0;
    while (s[n] != '\0' && s[n] != '*') {
        n++;
    }
    if (n >= buf_len) {
        return -1;
    }
    memcpy(buf, s, n);
    buf[n] = '\0';

    int count = 0;
    char *p = buf;
    fields[count++] = p;
    for (; *p != '\0'; p++) {
        if (*p == ',') {
            *p = '\0';
            if (count >= max_fields) {
                break;
            }
            fields[count++] = p + 1;
        }
    }
    return count;
}

bool nmea_parse_fixed(const char *s, int decimals, int64_t *out)
{
    if (s == NULL || decimals < 0 || decimals > 9) {
        return false;
    }
    bool negative = false;
    if (*s == '-' || *s == '+') {
        negative = (*s == '-');
        s++;
    }
    int64_t value = 0;
    int int_digits = 0;
    int frac_digits = 0;
    bool round_up = false;
    bool seen_point = false;
    for (; *s != '\0'; s++) {
        if (*s == '.') {
            if (seen_point) {
                return false;
            }
            seen_point = true;
            continue;
        }
        if (*s < '0' || *s > '9') {
            return false;
        }
        const int d = *s - '0';
        if (!seen_point) {
            if (++int_digits > 12) {
                return false;
            }
            value = value * 10 + d;
        } else if (frac_digits < decimals) {
            value = value * 10 + d;
            frac_digits++;
        } else if (frac_digits == decimals) {
            round_up = (d >= 5);
            frac_digits++;
        }
    }
    if (int_digits == 0 && frac_digits == 0) {
        return false;
    }
    for (int i = (frac_digits > decimals ? decimals : frac_digits); i < decimals; i++) {
        value *= 10;
    }
    if (round_up) {
        value++;
    }
    *out = negative ? -value : value;
    return true;
}

bool nmea_parse_coord(const char *value, const char *hemisphere, bool is_longitude, int32_t *out_e7)
{
    if (value == NULL || hemisphere == NULL || value[0] == '\0' || hemisphere[0] == '\0' ||
        hemisphere[1] != '\0') {
        return false;
    }
    const char *point = strchr(value, '.');
    const size_t int_len = point != NULL ? (size_t)(point - value) : strlen(value);
    const size_t deg_len = is_longitude ? 3u : 2u;
    if (int_len != deg_len + 2u) {
        return false;
    }
    int64_t degrees = 0;
    for (size_t i = 0; i < deg_len; i++) {
        if (value[i] < '0' || value[i] > '9') {
            return false;
        }
        degrees = degrees * 10 + (value[i] - '0');
    }
    int64_t minutes_e7 = 0;
    if (!nmea_parse_fixed(value + deg_len, 7, &minutes_e7) || minutes_e7 < 0 || minutes_e7 >= 600000000LL) {
        return false;
    }
    int64_t e7 = degrees * 10000000LL + (minutes_e7 + 30) / 60;
    const int64_t limit = is_longitude ? 1800000000LL : 900000000LL;
    if (e7 > limit) {
        return false;
    }
    const char h = hemisphere[0];
    if (is_longitude ? (h == 'W') : (h == 'S')) {
        e7 = -e7;
    } else if (h != (is_longitude ? 'E' : 'N')) {
        return false;
    }
    *out_e7 = (int32_t)e7;
    return true;
}

bool nmea_parse_rmc(const char *s, nmea_rmc_t *out)
{
    char buf[NMEA_MAX_SENTENCE + 1];
    char *f[NMEA_MAX_FIELDS];
    const int n = split_fields(s, buf, sizeof(buf), f, NMEA_MAX_FIELDS);
    /* $xxRMC,time,status,lat,N/S,lon,E/W,speed_kn,course,date,magvar,E/W[,mode[,nav_status]] */
    if (n < 10) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    const bool status_ok = (f[2][0] == 'A');
    const bool mode_ok = (n < 13) || (f[12][0] != 'N');
    if (!status_ok || !mode_ok) {
        return true;
    }
    int32_t lat = 0;
    int32_t lon = 0;
    if (!nmea_parse_coord(f[3], f[4], false, &lat) || !nmea_parse_coord(f[5], f[6], true, &lon)) {
        return true;
    }
    int64_t knots_x1000 = 0;
    if (f[7][0] != '\0' && (!nmea_parse_fixed(f[7], 3, &knots_x1000) || knots_x1000 < 0)) {
        knots_x1000 = 0;
    }
    /* 1 knot = 1.852 km/h: km/h x 100 = knots x 1000 x 1852 / 10000 */
    const int64_t kmh_x100 = (knots_x1000 * 1852 + 5000) / 10000;
    out->valid = true;
    out->lat_e7 = lat;
    out->lon_e7 = lon;
    out->speed_kmh_x100 = kmh_x100 > 0xFFFFFFFFLL ? 0xFFFFFFFFu : (uint32_t)kmh_x100;
    return true;
}

bool nmea_parse_gga(const char *s, nmea_gga_t *out)
{
    char buf[NMEA_MAX_SENTENCE + 1];
    char *f[NMEA_MAX_FIELDS];
    const int n = split_fields(s, buf, sizeof(buf), f, NMEA_MAX_FIELDS);
    /* $xxGGA,time,lat,N/S,lon,E/W,quality,satellites,hdop,altitude,M,separation,M,age,station */
    if (n < 10) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    int64_t v = 0;
    if (f[6][0] != '\0' && nmea_parse_fixed(f[6], 0, &v) && v >= 0 && v <= 9) {
        out->quality = (uint8_t)v;
    }
    if (f[7][0] != '\0' && nmea_parse_fixed(f[7], 0, &v) && v >= 0 && v <= 99) {
        out->satellites = (uint8_t)v;
    }
    if (out->quality > 0 && f[9][0] != '\0' && nmea_parse_fixed(f[9], 1, &v) && v > -100000 && v < 1000000) {
        out->has_altitude = true;
        out->altitude_dm = (int32_t)v;
    }
    return true;
}
