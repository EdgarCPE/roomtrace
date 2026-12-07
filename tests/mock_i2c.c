/*
 * Fake I2C bus for testing the sensor drivers without hardware. Replaces
 * i2c.c at link time and implements the same functions, backed by register
 * images the test fills in. The VEML7700 has 16-bit registers (two bytes,
 * little-endian, per register number); the BME280 has 8-bit registers.
 */
#include "mock_i2c.h"

#include <errno.h>
#include <string.h>

struct mock_dev mock_veml = { .addr = 0x10, .word_regs = 1 };
struct mock_dev mock_bme = { .addr = 0x76, .word_regs = 0 };

static struct mock_dev *find(uint16_t addr)
{
    if (addr == mock_veml.addr)
        return &mock_veml;
    if (addr == mock_bme.addr)
        return &mock_bme;
    return NULL;
}

void mock_reset(void)
{
    struct mock_dev v = { .addr = 0x10, .word_regs = 1 };
    struct mock_dev b = { .addr = 0x76, .word_regs = 0 };
    mock_veml = v;
    mock_bme = b;
}

int i2c_dev_open(struct i2c_dev *d, const char *bus, uint16_t addr)
{
    (void)bus;
    d->fd = 99;
    d->addr = addr;
    return 0;
}

int i2c_read_reg(struct i2c_dev *d, uint8_t reg, uint8_t *buf, uint16_t len)
{
    struct mock_dev *m = find(d->addr);
    if (!m || m->unplugged)
        return -EREMOTEIO;   /* what the kernel returns when nothing ACKs */
    m->reads++;
    if (m->word_regs) {
        if (len != 2)
            return -EINVAL;
        buf[0] = (uint8_t)(m->words[reg] & 0xFF);
        buf[1] = (uint8_t)(m->words[reg] >> 8);
    } else {
        if (reg + len > 256)
            return -EINVAL;
        memcpy(buf, &m->bytes[reg], len);
    }
    return 0;
}

int i2c_write_reg(struct i2c_dev *d, uint8_t reg, const uint8_t *data, uint16_t len)
{
    struct mock_dev *m = find(d->addr);
    if (!m || m->unplugged)
        return -EREMOTEIO;
    m->writes++;
    m->last_write_reg = reg;
    if (m->word_regs) {
        if (len != 2)
            return -EINVAL;
        m->words[reg] = (uint16_t)(data[0] | (data[1] << 8));
    } else {
        /* The BME280 data registers are read-only; only control registers change. */
        if (reg < 0xF2)
            return 0;
        memcpy(&m->bytes[reg], data, len);
    }
    return 0;
}

void i2c_dev_close(struct i2c_dev *d)
{
    d->fd = -1;
}
