/*
 * rt-light: reads the VEML7700 once per second and sends each reading to the
 * hub as JSON. A failed read never stops the process (see health.c).
 */
#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "health.h"
#include "i2c.h"
#include "loop.h"
#include "sender.h"
#include "util.h"
#include "veml7700.h"

#define PERIOD_MS 1000
#define RING_CAP  300   /* 5 minutes of readings while the hub is down */

struct light_src {
    struct i2c_dev dev;
};

static int src_init(struct light_src *s)
{
    return veml7700_init(&s->dev);
}

static int src_read(struct light_src *s, uint16_t *raw)
{
    return veml7700_read(&s->dev, raw);
}

int main(int argc, char **argv)
{
    rt_set_progname("rt-light");
    struct rt_opts o;
    if (rt_parse_opts(argc, argv, &o) < 0)
        return 2;
    if (rt_install_signals() < 0)
        return 1;

    struct sender tx;
    int r = sender_init(&tx, o.hub_path, "veml7700", o.buffer ? o.buffer : RING_CAP);
    if (r < 0) {
        rt_log("cannot set up hub socket %s: %s", o.hub_path, strerror(-r));
        return 1;
    }

    struct light_src src = { .dev = { .fd = -1 } };
    if ((r = i2c_dev_open(&src.dev, o.bus_path, VEML7700_ADDR)) < 0) {
        rt_log("cannot open %s: %s", o.bus_path, strerror(-r));
        sender_close(&tx);
        return 1;
    }

    rt_log("STARTUP pid=%ld sock=%s bus=%s", (long)getpid(), o.hub_path, o.bus_path);

    struct health h;
    health_init(&h, &tx);
    uint64_t seq = 0;

    if ((r = src_init(&src)) < 0)
        health_fail(&h, rt_mono_now(), r, seq);

    struct ticker t;
    ticker_init(&t, PERIOD_MS);
    while (!rt_stop) {
        int missed = ticker_wait(&t);
        if (missed < 0)
            continue;
        if (missed > 0)
            rt_log("LATE missed %d sample deadline(s)", missed);

        double now = rt_mono_now();
        if (health_should_try(&h, now)) {
            uint16_t raw = 0;
            if (h.failing && (r = src_init(&src)) < 0) {
                health_fail(&h, now, r, seq);
            } else if ((r = src_read(&src, &raw)) < 0) {
                health_fail(&h, now, r, seq);
            } else {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                health_ok(&h, now, seq);
                seq++;
                sender_reading(&tx, seq, &ts, "light", veml7700_lux(raw), 1, "lux",
                               raw, raw >= VEML7700_RAW_MAX ? "saturated" : NULL);
            }
        }

        if (o.heartbeat)
            sender_heartbeat(&tx, seq);
        else
            sender_flush(&tx);
    }

    rt_log("SHUTDOWN last seq=%llu", (unsigned long long)seq);
    sender_flush(&tx);
    sender_close(&tx);
    i2c_dev_close(&src.dev);
    return 0;
}
