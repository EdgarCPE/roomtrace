#ifndef RT_VEML7700_H
#define RT_VEML7700_H

#include <stdint.h>

#include "i2c.h"

#define VEML7700_ADDR    0x10
#define VEML7700_RAW_MAX 65535

/*
 * Gain 1/8 with 25 ms integration: the least sensitive setting, so direct
 * sun through the window doesn't saturate. Lux per count from the datasheet
 * resolution table (0.0576 lx at gain 1, 100 ms, times 8 for gain 1/8, times
 * 4 for 25 ms). Newer datasheet revisions list a slightly different base
 * value: check it against a light meter on the real sensor.
 */
#define VEML7700_LUX_PER_COUNT 1.8432

int veml7700_init(struct i2c_dev *d);
int veml7700_read(struct i2c_dev *d, uint16_t *raw);
double veml7700_lux(uint16_t raw);

#endif
