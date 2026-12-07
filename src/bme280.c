#include "bme280.h"
#include "util.h"

#include <errno.h>

#define REG_CALIB_A   0x88
#define REG_CHIP_ID   0xD0
#define REG_RESET     0xE0
#define REG_CALIB_B   0xE1
#define REG_CTRL_HUM  0xF2
#define REG_STATUS    0xF3
#define REG_CTRL_MEAS 0xF4
#define REG_CONFIG    0xF5
#define REG_DATA      0xF7

#define CHIP_ID_BME280 0x60
#define CHIP_ID_BMP280 0x58

#define STATUS_MEASURING 0x08
#define STATUS_IM_UPDATE 0x01

/* osrs_t x1, osrs_p x1, forced mode */
#define CTRL_MEAS_FORCED 0x25

/* Values the chip reports when that measurement was skipped. */
#define ADC_SKIPPED_20 0x80000
#define ADC_SKIPPED_16 0x8000

#define U16(p) ((uint16_t)((p)[0] | ((p)[1] << 8)))
#define S16(p) ((int16_t)U16(p))

static int write8(struct i2c_dev *d, uint8_t reg, uint8_t v)
{
    return i2c_write_reg(d, reg, &v, 1);
}

static int wait_status_clear(struct i2c_dev *d, uint8_t mask)
{
    for (int i = 0; i < 20; i++) {
        uint8_t st;
        int r = i2c_read_reg(d, REG_STATUS, &st, 1);
        if (r < 0)
            return r;
        if (!(st & mask))
            return 0;
        rt_sleep_ms(2);
    }
    return -ETIMEDOUT;
}

void bme280_parse_calib(const uint8_t a[26], const uint8_t b[7], struct bme280_calib *c)
{
    c->T1 = U16(a + 0);
    c->T2 = S16(a + 2);
    c->T3 = S16(a + 4);
    c->P1 = U16(a + 6);
    c->P2 = S16(a + 8);
    c->P3 = S16(a + 10);
    c->P4 = S16(a + 12);
    c->P5 = S16(a + 14);
    c->P6 = S16(a + 16);
    c->P7 = S16(a + 18);
    c->P8 = S16(a + 20);
    c->P9 = S16(a + 22);
    c->H1 = a[25];
    c->H2 = S16(b + 0);
    c->H3 = b[2];
    /* H4 and H5 are 12-bit signed values that share register 0xE5. */
    c->H4 = (int16_t)(((int16_t)(int8_t)b[3] * 16) | (b[4] & 0x0F));
    c->H5 = (int16_t)(((int16_t)(int8_t)b[5] * 16) | (b[4] >> 4));
    c->H6 = (int8_t)b[6];
}

/*
 * A BME280 answers at 0x76 or 0x77 depending on how the board is wired, so if
 * nothing answers at the current address, try the other one. d->addr is left
 * at whichever answered; if neither does, it goes back to where it was.
 */
static int read_chip_id(struct i2c_dev *d, uint8_t *id)
{
    int r = i2c_read_reg(d, REG_CHIP_ID, id, 1);
    if (r == 0)
        return 0;
    uint16_t first = d->addr;
    d->addr = (first == BME280_ADDR) ? BME280_ADDR_ALT : BME280_ADDR;
    if (i2c_read_reg(d, REG_CHIP_ID, id, 1) == 0) {
        rt_log("BME280 found at 0x%02x, not 0x%02x", d->addr, first);
        return 0;
    }
    d->addr = first;
    return r;
}

int bme280_init(struct i2c_dev *d, struct bme280_calib *cal)
{
    uint8_t id;
    int r = read_chip_id(d, &id);
    if (r < 0)
        return r;
    if (id == CHIP_ID_BMP280) {
        rt_log("chip id 0x58: this board is a BMP280, which has no humidity sensor");
        return -ENODEV;
    }
    if (id != CHIP_ID_BME280) {
        rt_log("unexpected chip id 0x%02x (expected 0x60)", id);
        return -ENODEV;
    }

    if ((r = write8(d, REG_RESET, 0xB6)) < 0)
        return r;
    rt_sleep_ms(3);
    if ((r = wait_status_clear(d, STATUS_IM_UPDATE)) < 0)
        return r;

    uint8_t a[26], b[7];
    if ((r = i2c_read_reg(d, REG_CALIB_A, a, sizeof a)) < 0)
        return r;
    if ((r = i2c_read_reg(d, REG_CALIB_B, b, sizeof b)) < 0)
        return r;
    bme280_parse_calib(a, b, cal);

    /* ctrl_hum only takes effect after the next ctrl_meas write. */
    if ((r = write8(d, REG_CTRL_HUM, 0x01)) < 0)
        return r;
    if ((r = write8(d, REG_CONFIG, 0x00)) < 0)
        return r;
    return write8(d, REG_CTRL_MEAS, 0x00);   /* sleep until the first forced read */
}

int bme280_read(struct i2c_dev *d, const struct bme280_calib *cal, struct bme280_reading *out)
{
    int r = write8(d, REG_CTRL_MEAS, CTRL_MEAS_FORCED);
    if (r < 0)
        return r;
    rt_sleep_ms(10);   /* about 9.3 ms worst case at x1 oversampling */
    if ((r = wait_status_clear(d, STATUS_MEASURING)) < 0)
        return r;

    uint8_t v[8];
    if ((r = i2c_read_reg(d, REG_DATA, v, sizeof v)) < 0)
        return r;

    int32_t adc_P = (int32_t)(((uint32_t)v[0] << 12) | ((uint32_t)v[1] << 4) | (v[2] >> 4));
    int32_t adc_T = (int32_t)(((uint32_t)v[3] << 12) | ((uint32_t)v[4] << 4) | (v[5] >> 4));
    int32_t adc_H = (int32_t)(((uint32_t)v[6] << 8) | v[7]);

    /*
     * Skipped values mean the chip lost its settings, e.g. it was replugged and
     * came back with humidity disabled. Report an error so it gets re-initialised.
     */
    if (adc_T == ADC_SKIPPED_20 || adc_P == ADC_SKIPPED_20 || adc_H == ADC_SKIPPED_16)
        return -EIO;

    int32_t t_fine;
    int32_t t = bme280_comp_t(cal, adc_T, &t_fine);
    out->temp_c = t / 100.0;
    out->press_hpa = bme280_comp_p(cal, adc_P, t_fine) / 256.0 / 100.0;
    out->hum_pct = bme280_comp_h(cal, adc_H, t_fine) / 1024.0;
    return 0;
}

/*
 * The three functions below follow the Bosch datasheet's integer code. Left
 * shifts of values that can be negative are written as multiplications, since
 * shifting a negative number left is undefined behaviour in C.
 */
int32_t bme280_comp_t(const struct bme280_calib *c, int32_t adc_T, int32_t *t_fine)
{
    int32_t var1 = (((adc_T >> 3) - ((int32_t)c->T1 * 2)) * (int32_t)c->T2) >> 11;
    int32_t var2 = (((((adc_T >> 4) - (int32_t)c->T1) * ((adc_T >> 4) - (int32_t)c->T1)) >> 12)
                    * (int32_t)c->T3) >> 14;
    *t_fine = var1 + var2;
    return (*t_fine * 5 + 128) >> 8;
}

uint32_t bme280_comp_p(const struct bme280_calib *c, int32_t adc_P, int32_t t_fine)
{
    int64_t var1 = (int64_t)t_fine - 128000;
    int64_t var2 = var1 * var1 * (int64_t)c->P6;
    var2 = var2 + var1 * (int64_t)c->P5 * 131072;               /* << 17 */
    var2 = var2 + (int64_t)c->P4 * 34359738368LL;               /* << 35 */
    var1 = ((var1 * var1 * (int64_t)c->P3) >> 8) + var1 * (int64_t)c->P2 * 4096;  /* << 12 */
    var1 = (((int64_t)1 << 47) + var1) * (int64_t)c->P1 >> 33;
    if (var1 == 0)
        return 0;   /* avoids division by zero */
    int64_t p = 1048576 - adc_P;
    p = ((p * 2147483648LL) - var2) * 3125 / var1;              /* p << 31 */
    var1 = ((int64_t)c->P9 * (p >> 13) * (p >> 13)) >> 25;
    var2 = ((int64_t)c->P8 * p) >> 19;
    p = ((p + var1 + var2) >> 8) + (int64_t)c->P7 * 16;         /* << 4 */
    return (uint32_t)p;
}

uint32_t bme280_comp_h(const struct bme280_calib *c, int32_t adc_H, int32_t t_fine)
{
    int32_t v = t_fine - 76800;
    v = ((((adc_H * 16384) - ((int32_t)c->H4 * 1048576) - ((int32_t)c->H5 * v)) + 16384) >> 15)
        * (((((((v * (int32_t)c->H6) >> 10) * (((v * (int32_t)c->H3) >> 11) + 32768)) >> 10)
             + 2097152) * (int32_t)c->H2 + 8192) >> 14);
    v = v - (((((v >> 15) * (v >> 15)) >> 7) * (int32_t)c->H1) >> 4);
    if (v < 0)
        v = 0;
    if (v > 419430400)
        v = 419430400;
    return (uint32_t)(v >> 12);
}
