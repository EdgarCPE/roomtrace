#include "veml7700.h"
#include "util.h"

#include <errno.h>

#define REG_ALS_CONF  0x00
#define REG_POWER_SAV 0x03
#define REG_ALS       0x04

/* ALS_GAIN bits 12:11 = 10 (x1/8), ALS_IT bits 9:6 = 1100 (25 ms), SD bit 0 = 0 (on). */
#define CONF_VALUE 0x1300

static int write16(struct i2c_dev *d, uint8_t reg, uint16_t v)
{
    uint8_t b[2] = { (uint8_t)(v & 0xFF), (uint8_t)(v >> 8) };   /* little-endian */
    return i2c_write_reg(d, reg, b, 2);
}

static int read16(struct i2c_dev *d, uint8_t reg, uint16_t *v)
{
    uint8_t b[2];
    int r = i2c_read_reg(d, reg, b, 2);
    if (r < 0)
        return r;
    *v = (uint16_t)(b[0] | (b[1] << 8));
    return 0;
}

int veml7700_init(struct i2c_dev *d)
{
    int r = write16(d, REG_ALS_CONF, CONF_VALUE);
    if (r < 0)
        return r;
    r = write16(d, REG_POWER_SAV, 0x0000);
    if (r < 0)
        return r;
    /* Wait past the first 25 ms integration so the first read isn't 0. */
    rt_sleep_ms(40);
    return 0;
}

/*
 * Reads the config back on every sample. A sensor that was unplugged and
 * plugged back in powers up with its default config, which may be shut down,
 * and would then return 0 lux with no I2C error at all. Treating a changed
 * config as an error sends it through the normal re-init path.
 */
int veml7700_read(struct i2c_dev *d, uint16_t *raw)
{
    uint16_t conf;
    int r = read16(d, REG_ALS_CONF, &conf);
    if (r < 0)
        return r;
    if (conf != CONF_VALUE)
        return -EIO;
    return read16(d, REG_ALS, raw);
}

/*
 * Linear conversion only. Vishay's app note gives a polynomial correction for
 * low gain, but it grows far too fast at direct-sun counts, so it isn't
 * applied until it has been checked against a light meter. The raw count is
 * sent with every reading so the conversion can be redone later.
 */
double veml7700_lux(uint16_t raw)
{
    return raw * VEML7700_LUX_PER_COUNT;
}
