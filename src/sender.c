#include "sender.h"
#include "util.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct jbuf {
    char buf[SENDER_MSG_MAX];
    size_t len;
    bool overflow;
};

static void jb_add(struct jbuf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void jb_add(struct jbuf *b, const char *fmt, ...)
{
    if (b->overflow)
        return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b->buf + b->len, sizeof b->buf - b->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof b->buf - b->len) {
        b->overflow = true;
        return;
    }
    b->len += (size_t)n;
}

static void jb_head(const struct sender *s, struct jbuf *b, const char *type,
                    uint64_t seq, const struct timespec *ts)
{
    struct timespec now;
    char when[40];
    if (!ts) {
        clock_gettime(CLOCK_REALTIME, &now);
        ts = &now;
    }
    if (rt_format_iso_ms(ts, when, sizeof when) < 0)
        strcpy(when, "1970-01-01T00:00:00.000Z");

    b->len = 0;
    b->overflow = false;
    jb_add(b, "{\"type\":\"%s\",\"sensor\":\"%s\",\"seq\":%llu,\"timestamp\":\"%s\"",
       type, s->sensor, (unsigned long long)seq, when);
}

static void jb_tail(struct jbuf *b)
{
    jb_add(b, "}");
}

static int try_send(struct sender *s, const char *buf, size_t len)
{
    ssize_t r = sendto(s->fd, buf, len, MSG_DONTWAIT | MSG_NOSIGNAL,
                       (const struct sockaddr *)&s->hub, s->hub_len);
    return r < 0 ? -errno : 0;
}

static void note_down(struct sender *s, int err)
{
    if (s->hub_down)
        return;
    s->hub_down = true;
    rt_log("HUB_UNREACHABLE %s errno=%d (%s), buffering readings",
           s->hub.sun_path, -err, strerror(-err));
}

static void note_up(struct sender *s, size_t resent)
{
    if (!s->hub_down)
        return;
    s->hub_down = false;
    rt_log("HUB_REACHABLE resent %zu buffered messages", resent);
}

static void push(struct sender *s, const struct jbuf *b)
{
    if (s->count == s->cap) {
        /* Oldest goes first; the hub sees the hole as a seq gap. */
        s->head = (s->head + 1) % s->cap;
        s->count--;
        s->dropped++;
        rt_log("BUFFER_FULL dropped oldest message (total dropped %lu)", s->dropped);
    }
    struct pending_msg *m = &s->ring[(s->head + s->count) % s->cap];
    memcpy(m->buf, b->buf, b->len);
    m->len = (uint16_t)b->len;
    s->count++;
}

int sender_flush(struct sender *s)
{
    size_t sent = 0;
    while (s->count > 0) {
        struct pending_msg *m = &s->ring[s->head];
        int r = try_send(s, m->buf, m->len);
        if (r < 0) {
            note_down(s, r);
            return r;
        }
        s->head = (s->head + 1) % s->cap;
        s->count--;
        sent++;
    }
    /* An empty buffer proves nothing about the hub; only a real send does. */
    if (sent > 0)
        note_up(s, sent);
    return 0;
}

/* Keeps order: a new message never overtakes ones already waiting. */
static int enqueue(struct sender *s, const struct jbuf *b)
{
    if (b->overflow) {
        rt_log("message longer than %d bytes, not sent", SENDER_MSG_MAX - 1);
        return -EMSGSIZE;
    }
    if (s->count == 0) {
        int r = try_send(s, b->buf, b->len);
        if (r == 0) {
            note_up(s, 0);
            return 0;
        }
        note_down(s, r);
        push(s, b);
        return r;
    }
    push(s, b);
    return sender_flush(s);
}

int sender_init(struct sender *s, const char *hub_path, const char *sensor,
                size_t ring_cap)
{
    memset(s, 0, sizeof *s);
    s->fd = -1;
    s->sensor = sensor;

    size_t plen = strlen(hub_path);
    if (plen >= sizeof s->hub.sun_path)
        return -ENAMETOOLONG;
    s->hub.sun_family = AF_UNIX;
    memcpy(s->hub.sun_path, hub_path, plen + 1);
    s->hub_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + plen + 1);

    s->ring = calloc(ring_cap, sizeof *s->ring);
    if (!s->ring)
        return -ENOMEM;
    s->cap = ring_cap;

    s->fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s->fd < 0) {
        int err = -errno;
        free(s->ring);
        s->ring = NULL;
        return err;
    }
    return 0;
}

int sender_reading(struct sender *s, uint64_t seq, const struct timespec *ts,
                   const char *measurement, double value, int decimals,
                   const char *unit, long raw, const char *flag)
{
    (void)raw;
    (void)flag;
    (void)seq;

    if (!isfinite(value))
        return -EINVAL;

    struct jbuf b;
    jb_head(s, &b, "reading", s->next_seq++, ts);
    jb_add(&b, ",\"measurement\":\"%s\",\"value\":%.*f,\"unit\":\"%s\"",
           measurement, decimals, value, unit);
    jb_tail(&b);
    return enqueue(s, &b);
}

int sender_status(struct sender *s, uint64_t seq, const char *status, const char *detail)
{
    (void)seq;
    struct jbuf b;
    jb_head(s, &b, "status", s->next_seq++, NULL);
    jb_add(&b, ",\"state\":\"%s\"", status);
    if (detail)
        jb_add(&b, ",\"detail\":\"%s\"", detail);
    jb_tail(&b);
    return enqueue(s, &b);
}

int sender_heartbeat(struct sender *s, uint64_t seq)
{
    (void)seq;

    /* The backlog goes first; if it can't, the hub is down anyway. */
    int r = sender_flush(s);
    if (r < 0)
        return r;

    struct jbuf b;
    jb_head(s, &b, "heartbeat", s->next_seq, NULL);
    jb_tail(&b);
    r = try_send(s, b.buf, b.len);
    if (r < 0) {
        /* Heartbeats are never resent, so an unsent one must not use up a
         * seq number: the hub would count it as a lost message. */
        note_down(s, r);
        return r;
    }
    s->next_seq++;
    note_up(s, 0);
    return 0;
}

void sender_close(struct sender *s)
{
    if (s->count > 0)
        rt_log("exiting with %zu unsent messages", s->count);
    if (s->fd >= 0)
        close(s->fd);
    s->fd = -1;
    free(s->ring);
    s->ring = NULL;
}
