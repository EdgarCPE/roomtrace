/*
 * combined_sensors.c - the single-process alternative for the Mechanism E
 * experiment: both sensors read from ONE process and ONE loop. Benchmark
 * build only; never installed.
 *
 * The per-sensor work is copied from src/rt_light.c and src/rt_climate.c and
 * uses the same modules (drivers, health, sender, ticker), so the two
 * configurations send the same messages to the hub at the same rates:
 *   every 1 s tick: VEML7700 read + light reading, light heartbeat
 *   every 10th tick: BME280 read + temperature/humidity/pressure readings
 *   every tick: BME280 heartbeat
 * Each sensor keeps its own sender (socket, seq, buffer) and health state,
 * so the hub sees "veml7700" and "bme280" exactly as from the two programs.
 * The only difference is that both share one address space and one thread.
 */
#include <string.h>
#include <unistd.h>

#include "bme280.h"
#include "health.h"
#include "i2c.h"
#include "loop.h"
#include "sender.h"
#include "util.h"
#include "veml7700.h"

#define TICK_MS        1000
#define READ_EVERY     10
#define LIGHT_RING_CAP 300
#define CLIM_RING_CAP  200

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
    rt_set_progname("rt-combined");
    struct rt_opts o;
    if (rt_parse_opts(argc, argv, &o) < 0)
        return 2;
    if (rt_install_signals() < 0)
        return 1;

    struct sender ltx, ctx;
    int r = sender_init(&ltx, o.hub_path, "veml7700", o.buffer ? o.buffer : LIGHT_RING_CAP);
    if (r < 0) {
        rt_log("cannot set up hub socket %s: %s", o.hub_path, strerror(-r));
        return 1;
    }
    r = sender_init(&ctx, o.hub_path, "bme280", o.buffer ? o.buffer : CLIM_RING_CAP);
    if (r < 0) {
        rt_log("cannot set up hub socket %s: %s", o.hub_path, strerror(-r));
        sender_close(&ltx);
        return 1;
    }

    struct i2c_dev ldev = { .fd = -1 }, cdev = { .fd = -1 };
    struct bme280_calib cal;
    if ((r = i2c_dev_open(&ldev, o.bus_path, VEML7700_ADDR)) < 0 ||
        (r = i2c_dev_open(&cdev, o.bus_path, BME280_ADDR)) < 0) {
        rt_log("cannot open %s: %s", o.bus_path, strerror(-r));
        i2c_dev_close(&ldev);
        sender_close(&ltx);
        sender_close(&ctx);
        return 1;
    }

    rt_log("STARTUP pid=%ld sock=%s bus=%s", (long)getpid(), o.hub_path, o.bus_path);

    struct health lh, ch;
    health_init(&lh, &ltx);
    health_init(&ch, &ctx);
    uint64_t lseq = 0, cseq = 0;

    if ((r = veml7700_init(&ldev)) < 0)
        health_fail(&lh, rt_mono_now(), r, lseq);
    if ((r = bme280_init(&cdev, &cal)) < 0)
        health_fail(&ch, rt_mono_now(), r, cseq);

    struct ticker t;
    ticker_init(&t, TICK_MS);
    unsigned long ticks = 0;
    while (!rt_stop) {
        int missed = ticker_wait(&t);
        if (missed < 0)
            continue;
        if (missed > 0)
            rt_log("LATE missed %d tick deadline(s)", missed);

        /* Light, as in rt_light.c. */
        double now = rt_mono_now();
        if (health_should_try(&lh, now)) {
            uint16_t raw = 0;
            if (lh.failing && (r = veml7700_init(&ldev)) < 0) {
                health_fail(&lh, now, r, lseq);
            } else if ((r = veml7700_read(&ldev, &raw)) < 0) {
                health_fail(&lh, now, r, lseq);
            } else {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                health_ok(&lh, now, lseq);
                lseq++;
                sender_reading(&ltx, lseq, &ts, "light", veml7700_lux(raw), 1, "lux",
                               raw, raw >= VEML7700_RAW_MAX ? "saturated" : NULL);
            }
        }

        /* Climate, as in rt_climate.c. */
        now = rt_mono_now();
        int due = ticks++ % READ_EVERY == 0;
        if (due && health_should_try(&ch, now)) {
            struct bme280_reading v;
            if (ch.failing && (r = bme280_init(&cdev, &cal)) < 0) {
                health_fail(&ch, now, r, cseq);
            } else if ((r = bme280_read(&cdev, &cal, &v)) < 0) {
                health_fail(&ch, now, r, cseq);
            } else {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                health_ok(&ch, now, cseq);
                cseq++;
                const char *flag = plausibility(&v);
                sender_reading(&ctx, cseq, &ts, "temperature", v.temp_c, 2, "C", -1, flag);
                sender_reading(&ctx, cseq, &ts, "humidity", v.hum_pct, 2, "%RH", -1, flag);
                sender_reading(&ctx, cseq, &ts, "pressure", v.press_hpa, 2, "hPa", -1, flag);
            }
        }

        if (o.heartbeat) {
            sender_heartbeat(&ltx, lseq);
            sender_heartbeat(&ctx, cseq);
        } else {
            sender_flush(&ltx);
            sender_flush(&ctx);
        }
    }

    rt_log("SHUTDOWN last seq light=%llu climate=%llu", (unsigned long long)lseq,
           (unsigned long long)cseq);
    sender_flush(&ltx);
    sender_flush(&ctx);
    sender_close(&ltx);
    sender_close(&ctx);
    i2c_dev_close(&ldev);
    i2c_dev_close(&cdev);
    return 0;
}
