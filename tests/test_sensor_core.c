/*
 * Unit tests for the sender (JSON format, buffering, overflow, bad input),
 * the error handling in health.c, and the fixed-rate ticker. No hardware.
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "health.h"
#include "loop.h"
#include "sender.h"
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

static char dir[] = "/tmp/rt-test-core.XXXXXX";
static char path[128];

static int bind_hub(void)
{
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    strcpy(a.sun_path, path);
    unlink(path);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        perror("bind");
        exit(1);
    }
    return fd;
}

/* Returns the next datagram, or NULL if none is waiting. */
static const char *recv_msg(int fd, char *buf, size_t len)
{
    ssize_t n = recv(fd, buf, len - 1, MSG_DONTWAIT);
    if (n < 0)
        return NULL;
    buf[n] = '\0';
    return buf;
}

static int drain(int fd)
{
    char b[512];
    int n = 0;
    while (recv_msg(fd, b, sizeof b))
        n++;
    return n;
}

static const struct timespec TS = { .tv_sec = 1796493600, .tv_nsec = 123000000 };   /* 2026-12-05T18:00:00.123Z */

static long seq_of(const char *m)
{
    const char *p = m ? strstr(m, "\"seq\":") : NULL;
    return p ? atol(p + 6) : -1;
}

/* The hub rejects extra or missing fields, so these compare whole messages. */
static void test_format(void)
{
    struct sender s;
    char b[512];
    int hub = bind_hub();
    sender_init(&s, path, "veml7700", 10);

    sender_reading(&s, 42, &TS, "light", 250.54, 1, "lux", 136, "saturated");
    const char *m = recv_msg(hub, b, sizeof b);
    CHECK(m && strcmp(m, "{\"type\":\"reading\",\"sensor\":\"veml7700\",\"seq\":0,"
                         "\"timestamp\":\"2026-12-05T18:00:00.123Z\",\"measurement\":\"light\","
                         "\"value\":250.5,\"unit\":\"lux\"}") == 0,
          "reading: exact JSON, seq starts at 0, no extra fields\n      %s", m ? m : "(nothing received)");

    sender_status(&s, 0, "read_error", "errno=5");
    m = recv_msg(hub, b, sizeof b);
    CHECK(m && strncmp(m, "{\"type\":\"status\",\"sensor\":\"veml7700\",\"seq\":1,", 44) == 0 &&
              strstr(m, "\"state\":\"read_error\",\"detail\":\"errno=5\"}"),
          "status: state and detail, next seq");

    sender_heartbeat(&s, 0);
    m = recv_msg(hub, b, sizeof b);
    CHECK(m && strncmp(m, "{\"type\":\"heartbeat\",\"sensor\":\"veml7700\",\"seq\":2,\"timestamp\":", 59) == 0 &&
              !strstr(m, "\"pid\""),
          "heartbeat: only the four common fields, next seq");
    sender_close(&s);
    close(hub);
}

static void test_bad_input(void)
{
    struct sender s;
    int hub = bind_hub();
    sender_init(&s, path, "bme280", 10);

    CHECK(sender_reading(&s, 1, &TS, "temperature", NAN, 2, "C", -1, NULL) == -EINVAL, "NaN reading is rejected");
    CHECK(sender_reading(&s, 1, &TS, "temperature", INFINITY, 2, "C", -1, NULL) == -EINVAL, "infinite reading is rejected");
    char longdetail[300];
    memset(longdetail, 'x', sizeof longdetail - 1);
    longdetail[sizeof longdetail - 1] = '\0';
    CHECK(sender_status(&s, 1, "read_error", longdetail) == -EMSGSIZE, "a message over 255 bytes is refused");
    CHECK(drain(hub) == 0 && s.count == 0, "nothing was sent or buffered for bad input");
    sender_close(&s);
    close(hub);
}

static void send_light(struct sender *s, double v)
{
    sender_reading(s, 0, &TS, "light", v, 1, "lux", -1, NULL);
}

static void test_buffering(void)
{
    struct sender s;
    char b[512];
    unlink(path);
    sender_init(&s, path, "veml7700", 3);   /* no hub yet */

    int r = sender_reading(&s, 0, &TS, "light", 1.0, 1, "lux", -1, NULL);
    CHECK(r < 0 && s.count == 1 && s.hub_down, "hub missing: reading is buffered (r=%d, buffered=%zu)", r, s.count);
    r = sender_heartbeat(&s, 0);
    CHECK(r < 0 && s.count == 1, "hub missing: heartbeat is not buffered");

    send_light(&s, 2.0);
    sender_heartbeat(&s, 0);
    send_light(&s, 3.0);
    CHECK(s.count == 3 && s.dropped == 0, "buffer holds 3 of 3");
    send_light(&s, 4.0);
    sender_heartbeat(&s, 0);
    send_light(&s, 5.0);
    CHECK(s.count == 3 && s.dropped == 2, "overflow drops the oldest (dropped=%lu)", s.dropped);

    int hub = bind_hub();
    r = sender_heartbeat(&s, 0);
    CHECK(r == 0 && s.count == 0 && !s.hub_down, "hub back: a heartbeat empties the buffer first");
    long seqs[4];
    for (int i = 0; i < 4; i++)
        seqs[i] = seq_of(recv_msg(hub, b, sizeof b));
    CHECK(seqs[0] == 2 && seqs[1] == 3 && seqs[2] == 4 && seqs[3] == 5,
          "no holes from unsent heartbeats: seq %ld, %ld, %ld, then heartbeat %ld",
          seqs[0], seqs[1], seqs[2], seqs[3]);

    /* A new reading must not overtake ones that are waiting. */
    close(hub);
    unlink(path);
    send_light(&s, 6.0);          /* hub gone again: buffered */
    hub = bind_hub();
    send_light(&s, 7.0);          /* hub is back: the buffered one goes first */
    long first = seq_of(recv_msg(hub, b, sizeof b));
    long second = seq_of(recv_msg(hub, b, sizeof b));
    CHECK(first == 6 && second == 7, "new reading does not overtake a buffered one (got %ld then %ld)", first, second);
    sender_close(&s);
    close(hub);
}

static void test_health(void)
{
    struct sender s;
    struct health h;
    unlink(path);
    sender_init(&s, path, "veml7700", 50);
    health_init(&h, &s);

    CHECK(health_should_try(&h, 0.0), "healthy sensor: always try");
    double t = 100.0;
    health_fail(&h, t, -5, 0);
    CHECK(h.failing && !health_should_try(&h, t + 0.5) && health_should_try(&h, t + 1.0), "first failure: retry after 1 s");

    int expect[] = { 2, 4, 8, 16, 30, 30 };
    int ok = 1;
    for (int i = 0; i < 6; i++) {
        t += h.backoff_s;
        health_fail(&h, t, -5, 0);
        if (h.backoff_s != expect[i])
            ok = 0;
    }
    CHECK(ok, "backoff doubles 2, 4, 8, 16 and stops at 30 s (now %d)", h.backoff_s);
    CHECK(h.degraded, "DEGRADED after more than 30 s of errors (%.0f s)", t - h.first_err);

    size_t before = s.count;
    health_ok(&h, t + 5, 7);
    CHECK(!h.failing && !h.degraded && s.count == before + 1, "first good read: RECOVERED sent, state cleared");
    health_ok(&h, t + 6, 8);
    CHECK(s.count == before + 1, "later good reads send nothing");

    health_fail(&h, t + 10, -5, 8);
    CHECK(!h.degraded && h.backoff_s == 1 && h.attempts == 1, "a new outage starts over at 1 s");
    sender_close(&s);
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void test_ticker(void)
{
    struct ticker tk;
    ticker_init(&tk, 50);
    double t0 = now_s();
    int missed = ticker_wait(&tk);
    double dt = now_s() - t0;
    CHECK(missed == 0 && dt > 0.045 && dt < 0.09, "on-time tick: waits one period (%.0f ms, missed %d)", dt * 1000, missed);

    rt_sleep_ms(170);   /* stall for 3+ periods, like a slow read */
    missed = ticker_wait(&tk);
    CHECK(missed >= 2 && missed <= 3, "after a 170 ms stall the missed deadlines are counted (%d)", missed);
    t0 = now_s();
    missed = ticker_wait(&tk);
    dt = now_s() - t0;
    CHECK(missed == 0 && dt < 0.09, "then it resumes the original schedule, no burst of catch-up ticks (%.0f ms)", dt * 1000);
}

int main(void)
{
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(path, sizeof path, "%s/hub.sock", dir);

    test_format();
    test_bad_input();
    test_buffering();
    test_health();
    test_ticker();

    unlink(path);
    rmdir(dir);
    printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
