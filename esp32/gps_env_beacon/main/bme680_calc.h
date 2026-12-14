/*
 * BME680 calibration parameters and compensation (floating-point formulas of the Bosch BME68x datasheet).
 *
 * This module has no ESP-IDF dependency. The host unit tests compile it with gcc.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BME680_CALIB1_REG 0x8A
#define BME680_CALIB1_LEN 23
#define BME680_CALIB2_REG 0xE1
#define BME680_CALIB2_LEN 14

typedef struct {
    uint16_t par_t1;
    int16_t par_t2;
    int8_t par_t3;
    uint16_t par_p1;
    int16_t par_p2;
    int8_t par_p3;
    int16_t par_p4;
    int16_t par_p5;
    int8_t par_p6;
    int8_t par_p7;
    int16_t par_p8;
    int16_t par_p9;
    uint8_t par_p10;
    uint16_t par_h1;
    uint16_t par_h2;
    int8_t par_h3;
    int8_t par_h4;
    int8_t par_h5;
    uint8_t par_h6;
    int8_t par_h7;
} bme680_calib_t;

typedef struct {
    float temperature_c;
    float humidity_pct;
    float pressure_pa;
} bme680_values_t;

/** Decode the two calibration blocks: 23 bytes from register 0x8A and 14 bytes from register 0xE1. */
void bme680_calib_parse(const uint8_t c1[BME680_CALIB1_LEN], const uint8_t c2[BME680_CALIB2_LEN],
                        bme680_calib_t *out);

/** Calculate temperature, humidity and pressure from the raw ADC values (20, 20 and 16 bits). */
void bme680_compensate(const bme680_calib_t *cal, uint32_t temp_adc, uint32_t press_adc, uint16_t hum_adc,
                       bme680_values_t *out);

#ifdef __cplusplus
}
#endif
