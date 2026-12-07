/*
 * rt-climate: reads the BME280 every 10 seconds and sends temperature,
 * humidity and pressure as three JSON messages sharing one seq. The loop
 * itself runs at 1 Hz so heartbeats go out every second, like rt-light's.
 */
#include <string.h>
#include <unistd.h>

#include "bme280.h"
#include "health.h"
#include "i2c.h"
#include "loop.h"
#include "sender.h"
#include "util.h"

#define TICK_MS     1000
#define READ_EVERY  10    /* ticks between readings */
#define RING_CAP    200   /* 10 minutes of readings (3 messages each) plus status */

struct climate_src {
    struct i2c_dev dev;
    struct bme280_calib cal;
};

static int src_init(struct climate_src *s)
{
    return bme280_init(&s->dev, &s->cal);
}

static int src_read(struct climate_src *s, struct bme280_reading *out)
{
    return bme280_read(&s->dev, &s->cal, out);
}

/* Values outside these ranges are still sent, but flagged so the hub can ignore them. */
static const char *plausibility(const struct bme280_reading *v)
{
    if (v->temp_c < -10.0 || v->temp_c > 60.0)
        return "implausible";
    if (v->press_hpa < 800.0 || v->press_hpa > 1100.0)
        return "implausible";
    return NULL;
}

int main(int argc, char **argv)
{
    rt_set_progname("rt-climate");
    struct rt_opts o;
    if (rt_parse_opts(argc, argv, &o) < 0)
        return 2;
    if (rt_install_signals() < 0)
        return 1;

    struct sender tx;
    int r = sender_init(&tx, o.hub_path, "BME280", o.buffer ? o.buffer : RING_CAP);
    if (r < 0) {
        rt_log("cannot set up hub socket %s: %s", o.hub_path, strerror(-r));
        return 1;
    }

    struct climate_src src = { .dev = { .fd = -1 } };
    if ((r = i2c_dev_open(&src.dev, o.bus_path, BME280_ADDR)) < 0) {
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
    ticker_init(&t, TICK_MS);
    unsigned long ticks = 0;
    while (!rt_stop) {
        int missed = ticker_wait(&t);
        if (missed < 0)
            continue;
        if (missed > 0)
            rt_log("LATE missed %d tick deadline(s)", missed);

        double now = rt_mono_now();
        bool due = ticks++ % READ_EVERY == 0;
        if (due && health_should_try(&h, now)) {
            struct bme280_reading v;
            if (h.failing && (r = src_init(&src)) < 0) {
                health_fail(&h, now, r, seq);
            } else if ((r = src_read(&src, &v)) < 0) {
                health_fail(&h, now, r, seq);
            } else {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                health_ok(&h, now, seq);
                seq++;
                const char *flag = plausibility(&v);
                sender_reading(&tx, seq, &ts, "temperature", v.temp_c, 2, "C", -1, flag);
                sender_reading(&tx, seq, &ts, "humidity", v.hum_pct, 2, "%RH", -1, flag);
                sender_reading(&tx, seq, &ts, "pressure", v.press_hpa, 2, "hPa", -1, flag);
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
