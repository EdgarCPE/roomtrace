#ifndef RT_BME280_H
#define RT_BME280_H

#include <stdint.h>

#include "i2c.h"

#define BME280_ADDR     0x76   /* SDO to GND (most boards, and our default) */
#define BME280_ADDR_ALT 0x77   /* SDO left open: Adafruit 2652 default */

struct bme280_calib {
    uint16_t T1;
    int16_t T2, T3;
    uint16_t P1;
    int16_t P2, P3, P4, P5, P6, P7, P8, P9;
    uint8_t H1, H3;
    int16_t H2, H4, H5;
    int8_t H6;
};

struct bme280_reading {
    double temp_c;
    double hum_pct;
    double press_hpa;
};

int bme280_init(struct i2c_dev *d, struct bme280_calib *cal);
int bme280_read(struct i2c_dev *d, const struct bme280_calib *cal, struct bme280_reading *out);

/* Exposed for the unit test. a = 0x88..0xA1 (26 bytes), b = 0xE1..0xE7 (7 bytes). */
void bme280_parse_calib(const uint8_t a[26], const uint8_t b[7], struct bme280_calib *cal);

/* Datasheet integer compensation. T in 0.01 degC, P in Pa as Q24.8, H in %RH as Q22.10. */
int32_t bme280_comp_t(const struct bme280_calib *c, int32_t adc_T, int32_t *t_fine);
uint32_t bme280_comp_p(const struct bme280_calib *c, int32_t adc_P, int32_t t_fine);
uint32_t bme280_comp_h(const struct bme280_calib *c, int32_t adc_H, int32_t t_fine);

#endif
