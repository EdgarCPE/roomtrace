/*
 * Unit tests that need no hardware: BME280 compensation against the Bosch
 * worked example, calibration byte unpacking, and timestamp formatting.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "bme280.h"
#include "util.h"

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

/*
 * Calibration and ADC values from the worked example in the Bosch BMP280
 * datasheet (section 3.12). The BME280 uses the same temperature and
 * pressure formulas, so the expected results carry over.
 */
static void test_bosch_example(void)
{
    struct bme280_calib c = {
        .T1 = 27504, .T2 = 26435, .T3 = -1000,
        .P1 = 36477, .P2 = -10685, .P3 = 3024, .P4 = 2855, .P5 = 140,
        .P6 = -7, .P7 = 15500, .P8 = -14600, .P9 = 6000,
    };
    int32_t t_fine;
    int32_t t = bme280_comp_t(&c, 519888, &t_fine);
    CHECK(t_fine == 128422, "t_fine = %d (expected 128422)", t_fine);
    CHECK(t == 2508, "temperature = %d (expected 2508, i.e. 25.08 C)", t);

    double pa = bme280_comp_p(&c, 415148, t_fine) / 256.0;
    CHECK(fabs(pa - 100653.27) < 0.5, "pressure = %.2f Pa (expected about 100653.27)", pa);
}

static void test_calib_unpacking(void)
{
    uint8_t a[26] = { 0 };
    uint8_t b[7] = { 0x6A, 0x01, 0x00, 0x13, 0x29, 0x03, 0x1E };
    a[0] = 0x70; a[1] = 0x6B;   /* T1 = 0x6B70 = 27504 */
    a[2] = 0x43; a[3] = 0x67;   /* T2 = 0x6743 = 26435 */
    a[4] = 0x18; a[5] = 0xFC;   /* T3 = 0xFC18 = -1000 */
    a[25] = 75;                 /* H1 */

    struct bme280_calib c;
    bme280_parse_calib(a, b, &c);
    CHECK(c.T1 == 27504 && c.T2 == 26435 && c.T3 == -1000,
          "T1..T3 = %u, %d, %d", c.T1, c.T2, c.T3);
    CHECK(c.H1 == 75 && c.H2 == 362 && c.H3 == 0, "H1..H3 = %u, %d, %u", c.H1, c.H2, c.H3);
    CHECK(c.H4 == 313, "H4 = %d (expected 313: 0x13 << 4 | low nibble 9)", c.H4);
    CHECK(c.H5 == 50, "H5 = %d (expected 50: 0x03 << 4 | high nibble 2)", c.H5);
    CHECK(c.H6 == 30, "H6 = %d", c.H6);

    uint8_t neg[7] = { 0, 0, 0, 0xFF, 0xFF, 0xFF, 0x80 };
    bme280_parse_calib(a, neg, &c);
    CHECK(c.H4 == -1 && c.H5 == -1 && c.H6 == -128,
          "negative H4/H5/H6 = %d, %d, %d (expected -1, -1, -128)", c.H4, c.H5, c.H6);
}

/* No official humidity example exists, so this only checks the output stays in 0..100 %RH. */
static void test_humidity_range(void)
{
    struct bme280_calib c = { .H1 = 75, .H2 = 362, .H3 = 0, .H4 = 313, .H5 = 50, .H6 = 30 };
    int ok = 1;
    double lo = 1e9, hi = -1e9;
    for (int32_t adc = 0; adc <= 65535; adc += 257) {
        double h = bme280_comp_h(&c, adc, 128422) / 1024.0;
        if (h < 0.0 || h > 100.0)
            ok = 0;
        if (h < lo) lo = h;
        if (h > hi) hi = h;
    }
    CHECK(ok, "humidity stays within 0..100 %%RH over the ADC range (%.1f..%.1f)", lo, hi);
}

static void test_timestamp(void)
{
    char buf[40];
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 123456789 };
    rt_format_iso_ms(&ts, buf, sizeof buf);
    CHECK(strcmp(buf, "1970-01-01T00:00:00.123Z") == 0, "timestamp = %s", buf);

    ts.tv_sec = 1796493600;   /* 2026-12-05T18:00:00Z */
    ts.tv_nsec = 5000000;
    rt_format_iso_ms(&ts, buf, sizeof buf);
    CHECK(strcmp(buf, "2026-12-05T18:00:00.005Z") == 0, "timestamp = %s", buf);
}

int main(void)
{
    test_bosch_example();
    test_calib_unpacking();
    test_humidity_range();
    test_timestamp();
    printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
