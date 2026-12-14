#include "gps_env_frame.h"

#include <math.h>
#include <string.h>

static int32_t clamp_round(float v, int32_t lo, int32_t hi)
{
    if (!(v == v)) { /* NaN */
        return 0;
    }
    const float r = roundf(v);
    if (r <= (float)lo) {
        return lo;
    }
    if (r >= (float)hi) {
        return hi;
    }
    return (int32_t)r;
}

size_t gps_env_frame_build(uint8_t *out, size_t cap, uint8_t seq, const gps_env_values_t *v)
{
    if (cap < GEB_FRAME_LEN) {
        return 0;
    }
    memset(out, 0, GEB_FRAME_LEN);
    vb_frame_put_header(out, VB_TYPE_GPS_ENV, seq);

    uint8_t flags = 0;
    if (v->gps_link) {
        flags |= GEB_FLAG_GPS_LINK;
        out[23] = v->satellites;
    }
    if (v->gps_link && v->fix) {
        flags |= GEB_FLAG_FIX;
        vb_put_i32(&out[5], v->lat_e7);
        vb_put_i32(&out[9], v->lon_e7);
        vb_put_u16(&out[13], vb_sat_u16(v->speed_kmh_x100));
        /* RMC gives the fix before GGA gives the altitude. Without the flag, a receiver reads 0 m as a value. */
        if (v->has_altitude) {
            flags |= GEB_FLAG_ALT;
            const int32_t alt = v->altitude_m < INT16_MIN ? INT16_MIN : (v->altitude_m > INT16_MAX ? INT16_MAX : v->altitude_m);
            vb_put_i16(&out[15], (int16_t)alt);
        }
    }
    if (v->env) {
        flags |= GEB_FLAG_ENV;
        vb_put_i16(&out[17], (int16_t)clamp_round(v->temperature_c * 100.0f, INT16_MIN, INT16_MAX));
        vb_put_u16(&out[19], (uint16_t)clamp_round(v->humidity_pct * 100.0f, 0, 10000));
        /* Pa to hPa x 10: 1 unit = 10 Pa */
        vb_put_u16(&out[21], (uint16_t)clamp_round(v->pressure_pa / 10.0f, 0, UINT16_MAX));
    }
    out[4] = flags;
    return GEB_FRAME_LEN;
}
