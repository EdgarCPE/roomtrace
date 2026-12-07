#ifndef RT_MOCK_I2C_H
#define RT_MOCK_I2C_H

#include <stdint.h>

#include "i2c.h"

struct mock_dev {
    uint16_t addr;
    int word_regs;          /* 1: 16-bit registers (VEML7700), 0: 8-bit (BME280) */
    int unplugged;          /* every transfer fails, like a disconnected board */
    uint16_t words[256];
    uint8_t bytes[256];
    unsigned reads, writes;
    uint8_t last_write_reg;
};

extern struct mock_dev mock_veml;
extern struct mock_dev mock_bme;

void mock_reset(void);

#endif
