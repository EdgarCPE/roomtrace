/*
 * fake_sensor.c - test-only sender that imitates a sensor process.
 *
 * Usage: fake_sensor <socket_path> <count> <interval_ms> [raw_message]
 * Without raw_message, sends valid BME280 temperature readings built with
 * RT_READING_FMT, with seq 0, 1, 2, ... raw_message "@heartbeat" instead
 * sends BME280 heartbeats built with RT_HEARTBEAT_FMT, and "@status" sends
 * VEML7700 "ok" status messages built with RT_STATUS_FMT (empty detail), so
 * the header's sender formats are tested too. "@file:PATH" sends the bytes
 * of file PATH exactly, NUL bytes included (up to 2 * RT_MSG_MAX, so an
 * oversized datagram can be sent too). Any other raw_message is sent
 * exactly as given (for bad-input and hand-built message tests).
 * Send failures are counted, not fatal, matching the sensor contract.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "roomtrace_msg.h"

static int parse_nonneg(const char *s, long *out)
{
    char *end;

    errno = 0;
    *out = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || *out < 0)
        return -1;
    return 0;
}

/* Writes "YYYY-MM-DDTHH:MM:SS.mmmZ" (RT_TS_LEN chars + NUL) into out. */
static int make_timestamp(char out[RT_TS_LEN + 1])
{
    struct timespec now;
    struct tm tm;
    int n;

    if (clock_gettime(CLOCK_REALTIME, &now) == -1)
        return -1;
    if (gmtime_r(&now.tv_sec, &tm) == NULL)
        return -1;
    if (strftime(out, RT_TS_LEN + 1, "%Y-%m-%dT%H:%M:%S", &tm) != 19)
        return -1;
    n = snprintf(out + 19, RT_TS_LEN + 1 - 19, ".%03ldZ", now.tv_nsec / 1000000L);
    return n == 5 ? 0 : -1;
}

static void sleep_ms(long ms)
{
    struct timespec req = { .tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000L };

    while (nanosleep(&req, &req) == -1 && errno == EINTR)
        ;
}

/* Read file name into buf (at most cap bytes). Length, or -1 (reported). */
static long read_bytes(const char *name, char *buf, size_t cap)
{
    FILE *f = fopen(name, "rb");
    size_t n;
    int bad;

    if (f == NULL) {
        fprintf(stderr, "fake_sensor: %s: %s\n", name, strerror(errno));
        return -1;
    }
    n = fread(buf, 1, cap, f);
    bad = ferror(f) || (n == cap && getc(f) != EOF);
    if (fclose(f) == EOF || bad) {
        fprintf(stderr, "fake_sensor: %s: cannot read, or over %zu bytes\n", name, cap);
        return -1;
    }
    return (long)n;
}

int main(int argc, char *argv[])
{
    static char file_msg[2 * RT_MSG_MAX];
    long file_len = -1;
    struct sockaddr_un addr;
    char msg[RT_MSG_MAX];
    char ts[RT_TS_LEN + 1];
    long count, interval_ms, sent = 0, failed = 0;
    int fd, status = 0;

    if (argc < 4 || argc > 5 || parse_nonneg(argv[2], &count) == -1 ||
        parse_nonneg(argv[3], &interval_ms) == -1) {
        fprintf(stderr, "usage: %s <socket_path> <count> <interval_ms> [raw_message]\n",
                argv[0]);
        return 1;
    }
    if (argc == 5 && strncmp(argv[4], "@file:", 6) == 0) {
        file_len = read_bytes(argv[4] + 6, file_msg, sizeof file_msg);
        if (file_len == -1)
            return 1;
    }
    if (strlen(argv[1]) >= sizeof addr.sun_path) {
        fprintf(stderr, "fake_sensor: socket path too long\n");
        return 1;
    }
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, argv[1], strlen(argv[1]) + 1);

    fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd == -1) {
        fprintf(stderr, "fake_sensor: socket: %s\n", strerror(errno));
        return 1;
    }

    for (long i = 0; i < count; i++) {
        const char *out = msg;
        size_t len;
        ssize_t n;

        if (file_len >= 0) {
            out = file_msg;
            len = (size_t)file_len;
        } else if (argc == 5 && strcmp(argv[4], "@heartbeat") != 0 &&
                   strcmp(argv[4], "@status") != 0) {
            out = argv[4];
            len = strlen(out);
        } else {
            unsigned long long seq = (unsigned long long)i;
            int m;

            if (make_timestamp(ts) == -1) {
                fprintf(stderr, "fake_sensor: cannot make timestamp\n");
                status = 1;
                break;
            }
            if (argc == 5 && strcmp(argv[4], "@heartbeat") == 0)
                m = snprintf(msg, sizeof msg, RT_HEARTBEAT_FMT, seq, RT_SENSOR_BME280, ts);
            else if (argc == 5)
                m = snprintf(msg, sizeof msg, RT_STATUS_FMT, seq, RT_SENSOR_VEML7700, ts,
                             RT_STATE_OK, "");
            else
                m = snprintf(msg, sizeof msg, RT_READING_FMT, seq, RT_SENSOR_BME280, ts,
                             RT_MEAS_TEMPERATURE, 22.41, RT_UNIT_C);
            if (m < 0 || m >= RT_MSG_MAX) {
                fprintf(stderr, "fake_sensor: message does not fit\n");
                status = 1;
                break;
            }
            len = (size_t)m;
        }

        /* MSG_DONTWAIT: a stuck hub must not freeze the sensor. */
        n = sendto(fd, out, len, MSG_DONTWAIT, (struct sockaddr *)&addr, sizeof addr);
        if (n == -1) {
            if (failed == 0)
                fprintf(stderr, "fake_sensor: sendto: %s\n", strerror(errno));
            failed++;
        } else if ((size_t)n != len) {
            failed++;
        } else {
            sent++;
        }
        if (interval_ms > 0)
            sleep_ms(interval_ms);
    }

    if (close(fd) == -1) {
        fprintf(stderr, "fake_sensor: close: %s\n", strerror(errno));
        status = 1;
    }
    printf("fake_sensor: sent=%ld failed=%ld\n", sent, failed);
    return status;
}
