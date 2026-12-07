#ifndef RT_I2C_H
#define RT_I2C_H

#include <stdint.h>

/* One device on an I2C bus. Every call returns 0 or -errno; nothing exits. */
struct i2c_dev {
    int fd;
    uint16_t addr;
};

int i2c_dev_open(struct i2c_dev *d, const char *bus, uint16_t addr);
int i2c_read_reg(struct i2c_dev *d, uint8_t reg, uint8_t *buf, uint16_t len);
int i2c_write_reg(struct i2c_dev *d, uint8_t reg, const uint8_t *data, uint16_t len);
void i2c_dev_close(struct i2c_dev *d);

#endif
