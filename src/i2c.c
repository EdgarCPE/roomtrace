#include "i2c.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <linux/i2c.h>
#include <linux/i2c-dev.h>

#define I2C_WRITE_MAX 32

int i2c_dev_open(struct i2c_dev *d, const char *bus, uint16_t addr)
{
    d->addr = addr;
    d->fd = open(bus, O_RDWR | O_CLOEXEC);
    if (d->fd < 0)
        return -errno;
    return 0;
}

/*
 * Register read as one combined transfer: write the register number, then a
 * repeated start and the read. I2C_RDWR carries the address in each message,
 * so the light and climate processes never fight over an I2C_SLAVE setting,
 * and the kernel runs the whole transfer without the other process cutting in.
 */
int i2c_read_reg(struct i2c_dev *d, uint8_t reg, uint8_t *buf, uint16_t len)
{
    struct i2c_msg msgs[2] = {
        { .addr = d->addr, .flags = 0, .len = 1, .buf = &reg },
        { .addr = d->addr, .flags = I2C_M_RD, .len = len, .buf = buf },
    };
    struct i2c_rdwr_ioctl_data xfer = { .msgs = msgs, .nmsgs = 2 };

    if (ioctl(d->fd, I2C_RDWR, &xfer) < 0)
        return -errno;
    return 0;
}

int i2c_write_reg(struct i2c_dev *d, uint8_t reg, const uint8_t *data, uint16_t len)
{
    uint8_t tmp[1 + I2C_WRITE_MAX];
    if (len > I2C_WRITE_MAX)
        return -EINVAL;
    tmp[0] = reg;
    memcpy(tmp + 1, data, len);

    struct i2c_msg msg = { .addr = d->addr, .flags = 0, .len = (uint16_t)(len + 1), .buf = tmp };
    struct i2c_rdwr_ioctl_data xfer = { .msgs = &msg, .nmsgs = 1 };

    if (ioctl(d->fd, I2C_RDWR, &xfer) < 0)
        return -errno;
    return 0;
}

void i2c_dev_close(struct i2c_dev *d)
{
    if (d->fd >= 0)
        close(d->fd);
    d->fd = -1;
}
