/*
 * Linked with mock_i2c.c to run the real sensor programs without hardware.
 * Fills both register images before main() runs. SIGUSR1 unplugs the sensors
 * and a second SIGUSR1 plugs them back in. Test builds only.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>

#include "mock_i2c.h"

static void toggle(int sig)
{
    (void)sig;
    mock_veml.unplugged = !mock_veml.unplugged;
    mock_bme.unplugged = !mock_bme.unplugged;
}

static void put16(int off, int v)
{
    mock_bme.bytes[off] = (uint8_t)(v & 0xFF);
    mock_bme.bytes[off + 1] = (uint8_t)((v >> 8) & 0xFF);
}

__attribute__((constructor)) static void mock_sensors_init(void)
{
    mock_veml.words[0x04] = 100;   /* 100 counts = 184.3 lux */

    /* Calibration and readings from the Bosch worked example: 25.08 C. */
    static const int cal[12] = { 27504, 26435, -1000, 36477, -10685, 3024,
                                 2855, 140, -7, 15500, -14600, 6000 };
    uint8_t *b = mock_bme.bytes;
    b[0xD0] = 0x60;
    for (int i = 0; i < 12; i++)
        put16(0x88 + 2 * i, cal[i]);
    b[0xA1] = 75;
    put16(0xE1, 362);
    b[0xE4] = 0x13; b[0xE5] = 0x29; b[0xE6] = 0x03;
    b[0xE7] = 30;
    b[0xF7] = 0x65; b[0xF8] = 0x5A; b[0xF9] = 0xC0;
    b[0xFA] = 0x7E; b[0xFB] = 0xED; b[0xFC] = 0x00;
    b[0xFD] = 0x60; b[0xFE] = 0x00;

    struct sigaction sa = { .sa_handler = toggle, .sa_flags = SA_RESTART };
    if (sigaction(SIGUSR1, &sa, NULL) < 0) {
        perror("sigaction");
        exit(1);
    }
}
