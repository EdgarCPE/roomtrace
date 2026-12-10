/*
 * fault_i2c.c - the test suite's mock I2C bus (tests/mock_i2c.c, included
 * unchanged) plus a fault switch on the VEML7700's register reads, for the
 * Mechanism E experiment. Benchmark builds only; never installed.
 *
 * If the environment variable RT_BENCH_FAULT names a file, every VEML7700
 * register read first checks it:
 *   file contains "crash"  ->  abort(), as a bug in the light driver would
 *   file contains "hang"   ->  the read blocks until the file is removed,
 *                              as a read stuck on a bad bus would
 *   no file                ->  normal mock read
 * BME280 reads are never faulted. The check costs one open() per light read
 * in both experiment configurations alike.
 */
#define i2c_read_reg mock_i2c_read_reg_inner
#include "../tests/mock_i2c.c"
#undef i2c_read_reg

#include <fcntl.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

int i2c_read_reg(struct i2c_dev *d, uint8_t reg, uint8_t *buf, uint16_t len);

static int fault_kind(const char *path)
{
    char c[8] = { 0 };
    int fd = open(path, O_RDONLY);
    if (fd == -1)
        return 0;
    ssize_t n = read(fd, c, sizeof c - 1);
    if (close(fd) == -1 || n <= 0)
        return 0;
    if (strncmp(c, "crash", 5) == 0)
        return 1;
    if (strncmp(c, "hang", 4) == 0)
        return 2;
    return 0;
}

int i2c_read_reg(struct i2c_dev *d, uint8_t reg, uint8_t *buf, uint16_t len)
{
    const char *path = getenv("RT_BENCH_FAULT");
    if (path && d->addr == mock_veml.addr) {
        int k = fault_kind(path);
        if (k == 1)
            abort();
        while (k == 2) {
            struct timespec ts = { 0, 100 * 1000 * 1000 };
            nanosleep(&ts, NULL);   /* EINTR just rechecks; SIGKILL still works */
            k = fault_kind(path);
        }
    }
    return mock_i2c_read_reg_inner(d, reg, buf, len);
}
