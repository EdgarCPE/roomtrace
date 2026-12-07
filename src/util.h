#ifndef RT_UTIL_H
#define RT_UTIL_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#define RT_DEFAULT_HUB "/tmp/roomtrace/hub.sock"
#define RT_DEFAULT_BUS "/dev/i2c-1"

struct rt_opts {
    const char *hub_path;
    const char *bus_path;
    bool heartbeat;       /* send a heartbeat message every tick */
    unsigned buffer;      /* hub-down buffer size in messages, 0 = program default */
};

/* Set by SIGTERM/SIGINT; main loops exit when it becomes non-zero. */
extern volatile sig_atomic_t rt_stop;

void rt_set_progname(const char *name);
void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int rt_format_iso_ms(const struct timespec *ts, char *buf, size_t len);
double rt_mono_now(void);
void rt_sleep_ms(long ms);
int rt_install_signals(void);
int rt_parse_opts(int argc, char **argv, struct rt_opts *o);

#endif
