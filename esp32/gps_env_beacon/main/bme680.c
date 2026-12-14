#include "bme680.h"

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "bme680";

#define REG_FIELD0 0x1D
#define REG_CTRL_GAS_0 0x70
#define REG_CTRL_GAS_1 0x71
#define REG_CTRL_HUM 0x72
#define REG_CTRL_MEAS 0x74
#define REG_CONFIG 0x75
#define REG_CHIP_ID 0xD0
#define REG_SOFT_RESET 0xE0

#define CHIP_ID 0x61
#define SOFT_RESET_CMD 0xB6
#define NEW_DATA_MSK 0x80
#define HEAT_OFF_MSK 0x08

/* Oversampling codes: 1 = x1, 2 = x2, 3 = x4. Forced mode = 01. */
#define OSRS_T 2
#define OSRS_P 3
#define OSRS_H 2
#define MODE_FORCED 1

/* The datasheet gives (2 + 4 + 2) x 1963 us + 4 x 477 us + 5 x 477 us + 1000 us = approximately 21 ms. */
#define MEAS_WAIT_MS 30
#define MEAS_POLL_MS 10
#define MEAS_POLL_COUNT 10

#define I2C_TIMEOUT_MS 50
#define I2C_SPEED_HZ 100000

static esp_err_t read_regs(bme680_t *s, uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_transmit_receive(s->dev, &reg, 1, buf, len, I2C_TIMEOUT_MS);
}

static esp_err_t write_reg(bme680_t *s, uint8_t reg, uint8_t value)
{
    const uint8_t buf[2] = {reg, value};
    return i2c_master_transmit(s->dev, buf, sizeof(buf), I2C_TIMEOUT_MS);
}

static esp_err_t update_reg(bme680_t *s, uint8_t reg, uint8_t mask, uint8_t value)
{
    uint8_t v = 0;
    esp_err_t err = read_regs(s, reg, &v, 1);
    if (err != ESP_OK) {
        return err;
    }
    return write_reg(s, reg, (uint8_t)((v & ~mask) | (value & mask)));
}

void bme680_close(bme680_t *s)
{
    if (s->dev != NULL) {
        (void)i2c_master_bus_rm_device(s->dev);
        s->dev = NULL;
    }
    if (s->bus != NULL) {
        (void)i2c_del_master_bus(s->bus);
        s->bus = NULL;
    }
}

esp_err_t bme680_open(const bme680_config_t *cfg, bme680_t *s)
{
    memset(s, 0, sizeof(*s));
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = -1,
        .sda_io_num = cfg->sda_gpio,
        .scl_io_num = cfg->scl_gpio,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = cfg->internal_pullups,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s->bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c_new_master_bus: %s", esp_err_to_name(err));
        return err;
    }

    /* Breakout boards use 0x77 (SDO high) or 0x76 (SDO to GND). */
    const uint8_t addrs[2] = {0x77, 0x76};
    s->address = 0;
    for (size_t i = 0; i < sizeof(addrs); i++) {
        if (i2c_master_probe(s->bus, addrs[i], I2C_TIMEOUT_MS) == ESP_OK) {
            s->address = addrs[i];
            break;
        }
    }
    if (s->address == 0) {
        bme680_close(s);
        return ESP_ERR_NOT_FOUND;
    }

    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = s->address,
        .scl_speed_hz = I2C_SPEED_HZ,
    };
    err = i2c_master_bus_add_device(s->bus, &dev_cfg, &s->dev);
    if (err != ESP_OK) {
        bme680_close(s);
        return err;
    }

    uint8_t id = 0;
    err = write_reg(s, REG_SOFT_RESET, SOFT_RESET_CMD);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(20));
        err = read_regs(s, REG_CHIP_ID, &id, 1);
    }
    if (err == ESP_OK && id != CHIP_ID) {
        ESP_LOGE(TAG, "chip ID 0x%02X at 0x%02X is not a BME680/BME688", id, s->address);
        err = ESP_ERR_INVALID_RESPONSE;
    }

    uint8_t c1[BME680_CALIB1_LEN];
    uint8_t c2[BME680_CALIB2_LEN];
    if (err == ESP_OK) {
        err = read_regs(s, BME680_CALIB1_REG, c1, sizeof(c1));
    }
    if (err == ESP_OK) {
        err = read_regs(s, BME680_CALIB2_REG, c2, sizeof(c2));
    }
    if (err == ESP_OK) {
        bme680_calib_parse(c1, c2, &s->calib);
        if (s->calib.par_t1 == 0 || s->calib.par_p1 == 0) {
            ESP_LOGE(TAG, "calibration data is empty");
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    /* Heater off, no gas conversion, IIR filter off. */
    if (err == ESP_OK) {
        err = update_reg(s, REG_CTRL_GAS_0, HEAT_OFF_MSK, HEAT_OFF_MSK);
    }
    if (err == ESP_OK) {
        err = update_reg(s, REG_CTRL_GAS_1, 0x1F, 0x00);
    }
    if (err == ESP_OK) {
        err = update_reg(s, REG_CONFIG, 0x1C, 0x00);
    }
    if (err != ESP_OK) {
        bme680_close(s);
        return err;
    }
    ESP_LOGI(TAG, "BME680 at 0x%02X", s->address);
    return ESP_OK;
}

esp_err_t bme680_read(bme680_t *s, bme680_values_t *out)
{
    if (s->dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    /* A change of ctrl_hum becomes active only after a write to ctrl_meas. Write the two registers each time,
     * because a short power loss of the sensor sets them back to the defaults. */
    esp_err_t err = update_reg(s, REG_CTRL_HUM, 0x07, OSRS_H);
    if (err == ESP_OK) {
        err = write_reg(s, REG_CTRL_MEAS, (uint8_t)((OSRS_T << 5) | (OSRS_P << 2) | MODE_FORCED));
    }
    if (err != ESP_OK) {
        return err;
    }

    vTaskDelay(pdMS_TO_TICKS(MEAS_WAIT_MS));
    uint8_t f[10];
    for (int i = 0; i < MEAS_POLL_COUNT; i++) {
        err = read_regs(s, REG_FIELD0, f, sizeof(f));
        if (err != ESP_OK) {
            return err;
        }
        if (f[0] & NEW_DATA_MSK) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(MEAS_POLL_MS));
    }
    if (!(f[0] & NEW_DATA_MSK)) {
        return ESP_ERR_TIMEOUT;
    }

    const uint32_t press_adc = ((uint32_t)f[2] << 12) | ((uint32_t)f[3] << 4) | ((uint32_t)f[4] >> 4);
    const uint32_t temp_adc = ((uint32_t)f[5] << 12) | ((uint32_t)f[6] << 4) | ((uint32_t)f[7] >> 4);
    const uint16_t hum_adc = (uint16_t)(((uint16_t)f[8] << 8) | f[9]);
    /* 0x80000 is the value of a skipped measurement. */
    if (temp_adc == 0x80000u || press_adc == 0x80000u) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    bme680_compensate(&s->calib, temp_adc, press_adc, hum_adc, out);
    return ESP_OK;
}
