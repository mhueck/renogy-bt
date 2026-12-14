#include "bme680_calc.h"

static uint16_t u16le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[1] << 8 | p[0]);
}

void bme680_calib_parse(const uint8_t c1[BME680_CALIB1_LEN], const uint8_t c2[BME680_CALIB2_LEN],
                        bme680_calib_t *out)
{
    /* c1[i] is register 0x8A + i. */
    out->par_t2 = (int16_t)u16le(&c1[0]);  /* 0x8A, 0x8B */
    out->par_t3 = (int8_t)c1[2];           /* 0x8C */
    out->par_p1 = u16le(&c1[4]);           /* 0x8E, 0x8F */
    out->par_p2 = (int16_t)u16le(&c1[6]);  /* 0x90, 0x91 */
    out->par_p3 = (int8_t)c1[8];           /* 0x92 */
    out->par_p4 = (int16_t)u16le(&c1[10]); /* 0x94, 0x95 */
    out->par_p5 = (int16_t)u16le(&c1[12]); /* 0x96, 0x97 */
    out->par_p7 = (int8_t)c1[14];          /* 0x98 */
    out->par_p6 = (int8_t)c1[15];          /* 0x99 */
    out->par_p8 = (int16_t)u16le(&c1[18]); /* 0x9C, 0x9D */
    out->par_p9 = (int16_t)u16le(&c1[20]); /* 0x9E, 0x9F */
    out->par_p10 = c1[22];                 /* 0xA0 */

    /* c2[i] is register 0xE1 + i. H1 and H2 share register 0xE2. */
    out->par_h2 = (uint16_t)(((uint16_t)c2[0] << 4) | (c2[1] >> 4));   /* 0xE1, 0xE2<7:4> */
    out->par_h1 = (uint16_t)(((uint16_t)c2[2] << 4) | (c2[1] & 0x0F)); /* 0xE3, 0xE2<3:0> */
    out->par_h3 = (int8_t)c2[3];                                       /* 0xE4 */
    out->par_h4 = (int8_t)c2[4];                                       /* 0xE5 */
    out->par_h5 = (int8_t)c2[5];                                       /* 0xE6 */
    out->par_h6 = c2[6];                                               /* 0xE7 */
    out->par_h7 = (int8_t)c2[7];                                       /* 0xE8 */
    out->par_t1 = u16le(&c2[8]);                                       /* 0xE9, 0xEA */
}

void bme680_compensate(const bme680_calib_t *cal, uint32_t temp_adc, uint32_t press_adc, uint16_t hum_adc,
                       bme680_values_t *out)
{
    /* Temperature */
    float var1 = (((float)temp_adc / 16384.0f) - ((float)cal->par_t1 / 1024.0f)) * (float)cal->par_t2;
    float var2 = (((float)temp_adc / 131072.0f) - ((float)cal->par_t1 / 8192.0f));
    var2 = var2 * var2 * ((float)cal->par_t3 * 16.0f);
    const float t_fine = var1 + var2;
    const float temp_c = t_fine / 5120.0f;
    out->temperature_c = temp_c;

    /* Pressure */
    var1 = (t_fine / 2.0f) - 64000.0f;
    var2 = var1 * var1 * ((float)cal->par_p6 / 131072.0f);
    var2 = var2 + (var1 * (float)cal->par_p5 * 2.0f);
    var2 = (var2 / 4.0f) + ((float)cal->par_p4 * 65536.0f);
    var1 = ((((float)cal->par_p3 * var1 * var1) / 16384.0f) + ((float)cal->par_p2 * var1)) / 524288.0f;
    var1 = (1.0f + (var1 / 32768.0f)) * (float)cal->par_p1;
    float press = 1048576.0f - (float)press_adc;
    if ((int)var1 != 0) {
        press = ((press - (var2 / 4096.0f)) * 6250.0f) / var1;
        var1 = ((float)cal->par_p9 * press * press) / 2147483648.0f;
        var2 = press * ((float)cal->par_p8 / 32768.0f);
        const float var3 = (press / 256.0f) * (press / 256.0f) * (press / 256.0f) * ((float)cal->par_p10 / 131072.0f);
        press = press + (var1 + var2 + var3 + ((float)cal->par_p7 * 128.0f)) / 16.0f;
    } else {
        press = 0.0f;
    }
    out->pressure_pa = press;

    /* Humidity */
    var1 = (float)hum_adc - (((float)cal->par_h1 * 16.0f) + (((float)cal->par_h3 / 2.0f) * temp_c));
    var2 = var1 * (((float)cal->par_h2 / 262144.0f) *
                   (1.0f + (((float)cal->par_h4 / 16384.0f) * temp_c) +
                    (((float)cal->par_h5 / 1048576.0f) * temp_c * temp_c)));
    const float var3 = (float)cal->par_h6 / 16384.0f;
    const float var4 = (float)cal->par_h7 / 2097152.0f;
    float hum = var2 + ((var3 + (var4 * temp_c)) * var2 * var2);
    if (hum > 100.0f) {
        hum = 100.0f;
    } else if (hum < 0.0f) {
        hum = 0.0f;
    }
    out->humidity_pct = hum;
}
