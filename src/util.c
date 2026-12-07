#include "util.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

volatile sig_atomic_t rt_stop;

static const char *progname = "rt-sensor";

void rt_set_progname(const char *name)
{
    progname = name;
}

/* Formats ts as UTC with milliseconds: 2026-12-05T18:00:00.123Z */
int rt_format_iso_ms(const struct timespec *ts, char *buf, size_t len)
{
    struct tm tm;
    if (!gmtime_r(&ts->tv_sec, &tm))
        return -1;
    size_t n = strftime(buf, len, "%Y-%m-%dT%H:%M:%S", &tm);
    if (n == 0)
        return -1;
    int m = snprintf(buf + n, len - n, ".%03ldZ", ts->tv_nsec / 1000000L);
    if (m < 0 || (size_t)m >= len - n)
        return -1;
    return (int)(n + (size_t)m);
}

void rt_log(const char *fmt, ...)
{
    struct timespec ts;
    char when[40];
    clock_gettime(CLOCK_REALTIME, &ts);
    if (rt_format_iso_ms(&ts, when, sizeof when) < 0)
        strcpy(when, "?");

    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s %s: ", when, progname);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

double rt_mono_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

void rt_sleep_ms(long ms)
{
    struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR && !rt_stop)
        ;
}

static void on_stop(int sig)
{
    (void)sig;
    rt_stop = 1;
}

/* No SA_RESTART, so a signal wakes clock_nanosleep and the loop sees rt_stop. */
int rt_install_signals(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);

    sa.sa_handler = on_stop;
    if (sigaction(SIGTERM, &sa, NULL) < 0 || sigaction(SIGINT, &sa, NULL) < 0)
        return -errno;
    return 0;
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [--sock PATH] [--bus PATH] [--buffer N] [--no-heartbeat]\n"
            "  --sock PATH     hub socket (default $ROOMTRACE_HUB or %s)\n"
            "  --bus PATH      I2C bus device (default %s)\n"
            "  --buffer N      messages kept while the hub is down (default set per program)\n"
            "  --no-heartbeat  do not send heartbeat messages\n",
            argv0, RT_DEFAULT_HUB, RT_DEFAULT_BUS);
}

/* A whole number between min and 100000. */
static int parse_count(const char *s, unsigned long min, unsigned *out)
{
    char *end;
    unsigned long v = strtoul(s, &end, 10);
    if (*s == '\0' || *end != '\0' || v < min || v > 100000)
        return -1;
    *out = (unsigned)v;
    return 0;
}

int rt_parse_opts(int argc, char **argv, struct rt_opts *o)
{
    const char *env = getenv("ROOMTRACE_HUB");
    o->hub_path = (env && *env) ? env : RT_DEFAULT_HUB;
    o->bus_path = RT_DEFAULT_BUS;
    o->heartbeat = true;
    o->buffer = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--sock") == 0 && i + 1 < argc) {
            o->hub_path = argv[++i];
        } else if (strcmp(a, "--bus") == 0 && i + 1 < argc) {
            o->bus_path = argv[++i];
        } else if (strcmp(a, "--no-heartbeat") == 0) {
            o->heartbeat = false;
        } else if (strcmp(a, "--buffer") == 0 && i + 1 < argc) {
            if (parse_count(argv[++i], 1, &o->buffer) < 0) {
                usage(argv[0]);
                return -1;
            }
        } else {
            usage(argv[0]);
            return -1;
        }
    }
    return 0;
}
