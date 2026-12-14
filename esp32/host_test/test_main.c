/*
 * Host unit tests for the parts of the firmware that have no ESP-IDF dependency.
 * Start them with `make -C esp32/host_test`.
 *
 * The golden frames below are also in the Android unit test VanBeaconTest.kt. If you change the frame
 * format, change the two tests together.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bme680_calc.h"
#include "gps_env_frame.h"
#include "nmea.h"
#include "vb_frame.h"

static int s_failures;
static int s_checks;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        s_checks++;                                                                                                    \
        if (!(cond)) {                                                                                                 \
            s_failures++;                                                                                              \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);                                   \
        }                                                                                                              \
    } while (0)

#define CHECK_EQ(a, b)                                                                                                 \
    do {                                                                                                               \
        s_checks++;                                                                                                    \
        const long long _a = (long long)(a), _b = (long long)(b);                                                      \
        if (_a != _b) {                                                                                                \
            s_failures++;                                                                                              \
            fprintf(stderr, "%s:%d: %s == %lld, expected %lld\n", __FILE__, __LINE__, #a, _a, _b);                     \
        }                                                                                                              \
    } while (0)

static void hex_to_bytes(const char *hex, uint8_t *out, size_t *len)
{
    size_t n = strlen(hex) / 2;
    for (size_t i = 0; i < n; i++) {
        unsigned v = 0;
        sscanf(hex + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
    *len = n;
}

static void check_bytes(const uint8_t *got, size_t got_len, const char *expected_hex)
{
    uint8_t exp[64];
    size_t exp_len = 0;
    hex_to_bytes(expected_hex, exp, &exp_len);
    CHECK_EQ(got_len, exp_len);
    if (got_len == exp_len && memcmp(got, exp, exp_len) != 0) {
        s_failures++;
        fprintf(stderr, "bytes differ:\n  got      ");
        for (size_t i = 0; i < got_len; i++) {
            fprintf(stderr, "%02x", got[i]);
        }
        fprintf(stderr, "\n  expected %s\n", expected_hex);
    }
}

static void test_checksum(void)
{
    CHECK(nmea_checksum_ok("$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A"));
    CHECK(nmea_checksum_ok("$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6a"));
    CHECK(!nmea_checksum_ok("$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6B"));
    CHECK(!nmea_checksum_ok("$GPRMC,123519,A,4807.039,N,01131.000,E,022.4,084.4,230394,003.1,W*6A"));
    CHECK(!nmea_checksum_ok("$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W"));
    CHECK(!nmea_checksum_ok("GPRMC*00"));
    CHECK(!nmea_checksum_ok("$GPTXT*3"));
    CHECK(!nmea_checksum_ok("$GPTXT,01,01,01,ANTENNA OK*35xx"));
    CHECK(nmea_checksum_ok("$GPTXT,01,01,01,ANTENNA OK*35"));
}

static void test_kind(void)
{
    CHECK_EQ(nmea_kind("$GNRMC,,V,,,,,,,,,,N,V*37"), NMEA_RMC);
    CHECK_EQ(nmea_kind("$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47"), NMEA_GGA);
    CHECK_EQ(nmea_kind("$GPTXT,01,01,01,ANTENNA OK*35"), NMEA_OTHER);
    CHECK_EQ(nmea_kind("$GN"), NMEA_OTHER);
}

static void test_fixed(void)
{
    int64_t v = 0;
    CHECK(nmea_parse_fixed("022.4", 3, &v));
    CHECK_EQ(v, 22400);
    CHECK(nmea_parse_fixed("-12.35", 1, &v));
    CHECK_EQ(v, -124);
    CHECK(nmea_parse_fixed("7", 2, &v));
    CHECK_EQ(v, 700);
    CHECK(nmea_parse_fixed(".5", 1, &v));
    CHECK_EQ(v, 5);
    CHECK(!nmea_parse_fixed("", 1, &v));
    CHECK(!nmea_parse_fixed("-", 1, &v));
    CHECK(!nmea_parse_fixed("1.2.3", 1, &v));
    CHECK(!nmea_parse_fixed("12a", 1, &v));
}

static void test_rmc(void)
{
    nmea_rmc_t r;
    CHECK(nmea_parse_rmc("$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A", &r));
    CHECK(r.valid);
    CHECK_EQ(r.lat_e7, 481173000);
    CHECK_EQ(r.lon_e7, 115166667);
    CHECK_EQ(r.speed_kmh_x100, 4148); /* 22.4 kn = 41.48 km/h */

    CHECK(nmea_parse_rmc("$GNRMC,083559.000,A,3354.9311,S,15112.5401,W,0.00,0.00,141226,,,A,V*08", &r));
    CHECK(r.valid);
    CHECK_EQ(r.lat_e7, -339155183);
    CHECK_EQ(r.lon_e7, -1512090017);
    CHECK_EQ(r.speed_kmh_x100, 0);

    /* ATGM336H without a fix */
    CHECK(nmea_parse_rmc("$GNRMC,,V,,,,,,,,,,N,V*37", &r));
    CHECK(!r.valid);

    /* Status A, but mode N: not valid */
    CHECK(nmea_parse_rmc("$GNRMC,083559.000,A,4807.038,N,01131.000,E,1.5,0.0,141226,,,N,V*03", &r));
    CHECK(!r.valid);

    CHECK(!nmea_parse_rmc("$GNRMC,1,A*00", &r));
}

static void test_gga(void)
{
    nmea_gga_t g;
    CHECK(nmea_parse_gga("$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47", &g));
    CHECK_EQ(g.quality, 1);
    CHECK_EQ(g.satellites, 8);
    CHECK(g.has_altitude);
    CHECK_EQ(g.altitude_dm, 5454);

    CHECK(nmea_parse_gga("$GNGGA,083559.000,3354.9311,S,15112.5401,W,1,12,0.8,-12.3,M,10.0,M,,*55", &g));
    CHECK_EQ(g.satellites, 12);
    CHECK_EQ(g.altitude_dm, -123);

    CHECK(nmea_parse_gga("$GNGGA,,,,,,0,00,25.5,,,,,,*64", &g));
    CHECK_EQ(g.quality, 0);
    CHECK_EQ(g.satellites, 0);
    CHECK(!g.has_altitude);
}

static void test_coord_limits(void)
{
    int32_t v = 0;
    CHECK(!nmea_parse_coord("4860.000", "N", false, &v)); /* minutes >= 60 */
    CHECK(!nmea_parse_coord("9100.000", "N", false, &v)); /* latitude > 90 */
    CHECK(!nmea_parse_coord("4807.038", "X", false, &v));
    CHECK(!nmea_parse_coord("4807.038", "", false, &v));
    CHECK(!nmea_parse_coord("04807.038", "N", false, &v)); /* 3 degree digits for a latitude */
    CHECK(nmea_parse_coord("4807", "N", false, &v));
    CHECK_EQ(v, 481166667);
}

static void test_gps_env_frame(void)
{
    const gps_env_values_t v = {
        .fix = true,
        .env = true,
        .gps_link = true,
        .lat_e7 = 481173000,
        .lon_e7 = 115166667,
        .speed_kmh_x100 = 4148,
        .has_altitude = true,
        .altitude_m = 545,
        .satellites = 8,
        .temperature_c = 21.53f,
        .humidity_pct = 45.67f,
        .pressure_pa = 101325.0f,
    };
    uint8_t f[VB_FRAME_MAX_LEN];
    const size_t n = gps_env_frame_build(f, sizeof(f), 0x2A, &v);
    check_bytes(f, n, "5653012a0f081eae1ccb4ddd06341021026908d711952708");

    /* With a fix but without a GGA altitude, the altitude flag is clear and the altitude is 0. */
    gps_env_values_t no_alt = v;
    no_alt.has_altitude = false;
    const size_t n1 = gps_env_frame_build(f, sizeof(f), 0x2A, &no_alt);
    check_bytes(f, n1, "5653012a07081eae1ccb4ddd06341000006908d711952708");

    /* Without fix and environment data, the value fields are 0. */
    gps_env_values_t empty = v;
    empty.fix = false;
    empty.env = false;
    const size_t n2 = gps_env_frame_build(f, sizeof(f), 0x00, &empty);
    check_bytes(f, n2, "565301000400000000000000000000000000000000000008");

    CHECK_EQ(gps_env_frame_build(f, 10, 0, &v), 0);
}

static void test_status_frame(void)
{
    const vb_status_t st = {
        .fw_version = 1,
        .reset_code = VB_RESET_TASK_WDT,
        .uptime_s = 3725,
        .boot_count = 42,
        .wdt_resets = 3,
        .panic_resets = 1,
        .brownout_resets = 7,
        .sw_resets = 2,
        .ble_recoveries = 4,
        .sensor_recoveries = {5, 6},
        .primary_type = VB_TYPE_GPS_ENV,
    };
    uint8_t f[VB_FRAME_MAX_LEN];
    const size_t n = vb_frame_build_status(f, sizeof(f), 0x10, &st);
    check_bytes(f, n, "5653f01001068d0e00002a00030001000700020004050601");
}

static void test_adv_data(void)
{
    uint8_t frame[VB_FRAME_MAX_LEN];
    size_t frame_len = 0;
    hex_to_bytes("5653012a0f081eae1ccb4ddd06341021026908d711952708", frame, &frame_len);
    uint8_t adv[VB_ADV_MAX_LEN];
    const size_t n = vb_adv_data_build(adv, sizeof(adv), frame, frame_len);
    check_bytes(adv, n, "0201061bffffff5653012a0f081eae1ccb4ddd06341021026908d711952708");

    uint8_t too_long[VB_FRAME_MAX_LEN + 1] = {0};
    CHECK_EQ(vb_adv_data_build(adv, sizeof(adv), too_long, sizeof(too_long)), 0);
}

static void test_bme680(void)
{
    /* H1 and H2 share register 0xE2: H2 uses the high nibble, H1 the low nibble. */
    uint8_t c1[BME680_CALIB1_LEN] = {0};
    uint8_t c2[BME680_CALIB2_LEN] = {0};
    c2[0] = 0x3F; /* 0xE1: H2 MSB */
    c2[1] = 0xFC; /* 0xE2: H2 low nibble 0xF, H1 low nibble 0xC */
    c2[2] = 0x2F; /* 0xE3: H1 MSB */
    c2[8] = 0x69; /* 0xE9: T1 LSB */
    c2[9] = 0x65; /* 0xEA: T1 MSB */
    c1[0] = 0x44; /* 0x8A: T2 LSB */
    c1[1] = 0x66; /* 0x8B: T2 MSB */
    c1[2] = 0x03; /* 0x8C: T3 */
    c1[14] = 0x1F; /* 0x98: P7 */
    c1[15] = 0x1E; /* 0x99: P6 */
    bme680_calib_t cal;
    bme680_calib_parse(c1, c2, &cal);
    CHECK_EQ(cal.par_h2, 0x3FF);
    CHECK_EQ(cal.par_h1, 0x2FC);
    CHECK_EQ(cal.par_t1, 0x6569);
    CHECK_EQ(cal.par_t2, 0x6644);
    CHECK_EQ(cal.par_t3, 3);
    CHECK_EQ(cal.par_p7, 0x1F);
    CHECK_EQ(cal.par_p6, 0x1E);

    /* Calibration values of the type that a real BME680 has. The results must be plausible. */
    const bme680_calib_t typ = {
        .par_t1 = 25897, .par_t2 = 26180, .par_t3 = 3,
        .par_p1 = 36443, .par_p2 = -10347, .par_p3 = 88, .par_p4 = 6627, .par_p5 = -97,
        .par_p6 = 30, .par_p7 = 31, .par_p8 = -4001, .par_p9 = -2709, .par_p10 = 30,
        .par_h1 = 764, .par_h2 = 1023, .par_h3 = 0, .par_h4 = 45, .par_h5 = 20, .par_h6 = 120, .par_h7 = -100,
    };
    bme680_values_t out;
    bme680_compensate(&typ, 500000, 350000, 25000, &out);
    CHECK(fabsf(out.temperature_c - 26.73f) < 0.05f);
    CHECK(out.pressure_pa > 30000.0f && out.pressure_pa < 110000.0f);
    CHECK(out.humidity_pct >= 0.0f && out.humidity_pct <= 100.0f);
}

int main(void)
{
    test_checksum();
    test_kind();
    test_fixed();
    test_rmc();
    test_gga();
    test_coord_limits();
    test_gps_env_frame();
    test_status_frame();
    test_adv_data();
    test_bme680();
    if (s_failures != 0) {
        fprintf(stderr, "%d of %d checks failed\n", s_failures, s_checks);
        return 1;
    }
    printf("%d checks passed\n", s_checks);
    return 0;
}
