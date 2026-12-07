/*
 * Driver tests against the fake I2C bus in mock_i2c.c: register setup,
 * byte decoding, and the error paths (wrong chip, lost config, skipped
 * measurement, unplugged board). No hardware needed.
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>

#include "bme280.h"
#include "mock_i2c.h"
#include "veml7700.h"

static int failures;

#define CHECK(cond, ...)                         \
    do {                                         \
        if (cond) {                              \
            printf("ok    ");                    \
        } else {                                 \
            printf("FAIL  ");                    \
            failures++;                          \
        }                                        \
        printf(__VA_ARGS__);                     \
        printf("\n");                            \
    } while (0)

static void test_veml7700(void)
{
    struct i2c_dev d;
    uint16_t raw = 0;
    mock_reset();
    i2c_dev_open(&d, "mock", VEML7700_ADDR);

    int r = veml7700_init(&d);
    CHECK(r == 0 && mock_veml.words[0x00] == 0x1300 && mock_veml.words[0x03] == 0,
          "VEML7700 init writes config 0x1300 (gain 1/8, 25 ms, on) and power saving off");

    mock_veml.words[0x04] = 1000;
    r = veml7700_read(&d, &raw);
    CHECK(r == 0 && raw == 1000, "VEML7700 read returns the ALS count (%u)", raw);
    CHECK(fabs(veml7700_lux(1000) - 1843.2) < 0.01, "1000 counts = %.1f lux", veml7700_lux(1000));
    CHECK(fabs(veml7700_lux(VEML7700_RAW_MAX) - 120794.1) < 0.1,
          "full scale = %.0f lux, above direct sun through glass", veml7700_lux(VEML7700_RAW_MAX));

    mock_veml.words[0x00] = 0x0001;   /* power-on default after a replug: shut down */
    r = veml7700_read(&d, &raw);
    CHECK(r == -EIO, "lost config after a replug is reported as an error (r=%d)", r);
    r = veml7700_init(&d);
    CHECK(r == 0 && veml7700_read(&d, &raw) == 0, "re-init after a replug makes reads work again");

    mock_veml.unplugged = 1;
    CHECK(veml7700_read(&d, &raw) == -EREMOTEIO, "unplugged sensor: read fails with EREMOTEIO");
    CHECK(veml7700_init(&d) == -EREMOTEIO, "unplugged sensor: init fails with EREMOTEIO");
}

static void put16(uint8_t *regs, int off, int v)
{
    regs[off] = (uint8_t)(v & 0xFF);
    regs[off + 1] = (uint8_t)((v >> 8) & 0xFF);
}

/* Calibration from the Bosch worked example, plus typical humidity values. */
static void load_bme_image(void)
{
    uint8_t *b = mock_bme.bytes;
    b[0xD0] = 0x60;
    int cal[12] = { 27504, 26435, -1000, 36477, -10685, 3024, 2855, 140, -7, 15500, -14600, 6000 };
    for (int i = 0; i < 12; i++)
        put16(b, 0x88 + 2 * i, cal[i]);
    b[0xA1] = 75;                          /* H1 */
    put16(b, 0xE1, 362);                   /* H2 */
    b[0xE3] = 0;                           /* H3 */
    b[0xE4] = 0x13; b[0xE5] = 0x29; b[0xE6] = 0x03;   /* H4 = 313, H5 = 50 */
    b[0xE7] = 30;                          /* H6 */

    /* adc_P = 415148, adc_T = 519888, adc_H = 0x6000 */
    b[0xF7] = 0x65; b[0xF8] = 0x5A; b[0xF9] = 0xC0;
    b[0xFA] = 0x7E; b[0xFB] = 0xED; b[0xFC] = 0x00;
    b[0xFD] = 0x60; b[0xFE] = 0x00;
}

static void test_bme280(void)
{
    struct i2c_dev d;
    struct bme280_calib cal;
    struct bme280_reading v;
    mock_reset();
    i2c_dev_open(&d, "mock", BME280_ADDR);

    mock_bme.bytes[0xD0] = 0x58;
    CHECK(bme280_init(&d, &cal) == -ENODEV, "chip id 0x58 (BMP280, no humidity) is refused");
    mock_bme.bytes[0xD0] = 0x99;
    CHECK(bme280_init(&d, &cal) == -ENODEV, "unknown chip id is refused");

    load_bme_image();
    int r = bme280_init(&d, &cal);
    CHECK(r == 0, "BME280 init with chip id 0x60 succeeds (r=%d)", r);
    CHECK(mock_bme.bytes[0xF2] == 0x01 && mock_bme.bytes[0xF5] == 0x00 && mock_bme.bytes[0xF4] == 0x00,
          "init sets humidity x1, filter off, sleep mode");
    CHECK(cal.T1 == 27504 && cal.P9 == 6000 && cal.H4 == 313 && cal.H5 == 50,
          "calibration read from registers (T1=%u P9=%d H4=%d H5=%d)", cal.T1, cal.P9, cal.H4, cal.H5);

    r = bme280_read(&d, &cal, &v);
    CHECK(r == 0, "forced-mode read succeeds (r=%d)", r);
    CHECK(mock_bme.bytes[0xF4] == 0x25, "read triggers forced mode (ctrl_meas = 0x%02x)", mock_bme.bytes[0xF4]);
    CHECK(fabs(v.temp_c - 25.08) < 0.005, "temperature = %.2f C (expected 25.08)", v.temp_c);
    CHECK(fabs(v.press_hpa - 1006.53) < 0.01, "pressure = %.2f hPa (expected 1006.53)", v.press_hpa);
    CHECK(v.hum_pct >= 0.0 && v.hum_pct <= 100.0, "humidity = %.2f %%RH (in range)", v.hum_pct);

    mock_bme.bytes[0xFD] = 0x80; mock_bme.bytes[0xFE] = 0x00;
    CHECK(bme280_read(&d, &cal, &v) == -EIO, "skipped humidity (0x8000, settings lost) is an error");
    mock_bme.bytes[0xFD] = 0x60;
    mock_bme.bytes[0xFA] = 0x80; mock_bme.bytes[0xFB] = 0x00; mock_bme.bytes[0xFC] = 0x00;
    CHECK(bme280_read(&d, &cal, &v) == -EIO, "skipped temperature (0x80000) is an error");
    load_bme_image();

    mock_bme.bytes[0xF3] = 0x08;   /* stuck "measuring" */
    CHECK(bme280_read(&d, &cal, &v) == -ETIMEDOUT, "a measurement that never finishes times out");
    mock_bme.bytes[0xF3] = 0x00;

    mock_bme.unplugged = 1;
    CHECK(bme280_read(&d, &cal, &v) == -EREMOTEIO, "unplugged sensor: read fails with EREMOTEIO");
    CHECK(bme280_init(&d, &cal) == -EREMOTEIO, "unplugged sensor: init fails with EREMOTEIO");
    CHECK(d.addr == BME280_ADDR, "after both addresses fail, the address is back at 0x%02x", BME280_ADDR);
}

/* Adafruit's BME280 board answers at 0x77 unless its SDO pin is tied to GND. */
static void test_bme280_alt_address(void)
{
    struct i2c_dev d;
    struct bme280_calib cal;
    struct bme280_reading v;

    mock_reset();
    mock_bme.addr = BME280_ADDR_ALT;
    load_bme_image();
    i2c_dev_open(&d, "mock", BME280_ADDR);
    int r = bme280_init(&d, &cal);
    CHECK(r == 0 && d.addr == BME280_ADDR_ALT, "sensor at 0x77 is found when 0x76 is tried first (r=%d, addr=0x%02x)", r, d.addr);
    CHECK(bme280_read(&d, &cal, &v) == 0 && v.temp_c > 25.0 && v.temp_c < 25.2,
          "reads work at 0x77 (%.2f C)", v.temp_c);

    mock_bme.unplugged = 1;
    CHECK(bme280_init(&d, &cal) == -EREMOTEIO && d.addr == BME280_ADDR_ALT,
          "replug test: init fails when unplugged and keeps the address it had (0x%02x)", d.addr);
    mock_bme.unplugged = 0;
    CHECK(bme280_init(&d, &cal) == 0, "init works again once it is plugged back in");

    mock_reset();
    load_bme_image();
    i2c_dev_open(&d, "mock", BME280_ADDR);
    CHECK(bme280_init(&d, &cal) == 0 && d.addr == BME280_ADDR, "sensor at 0x76 stays at 0x76");
}

int main(void)
{
    test_veml7700();
    test_bme280();
    test_bme280_alt_address();
    printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
