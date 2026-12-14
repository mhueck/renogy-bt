/*
 * BME680 / BME688 I2C driver for temperature, humidity and pressure. The gas heater stays off: it heats
 * the sensor and makes the temperature and humidity values incorrect.
 */
#pragma once

#include <stdbool.h>

#include "bme680_calc.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

typedef struct {
    int sda_gpio;
    int scl_gpio;
    bool internal_pullups;
} bme680_config_t;

typedef struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t dev;
    uint8_t address;
    bme680_calib_t calib;
} bme680_t;

/** Open the I2C bus, find the sensor at 0x77 or 0x76, reset it and read the calibration. */
esp_err_t bme680_open(const bme680_config_t *cfg, bme680_t *out);

/** Do one forced-mode measurement. The call takes approximately 30 ms. */
esp_err_t bme680_read(bme680_t *s, bme680_values_t *out);

/** Release the device and the bus. The next bme680_open starts from a clean bus. */
void bme680_close(bme680_t *s);
