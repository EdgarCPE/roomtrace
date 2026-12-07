#ifndef RT_SENDER_H
#define RT_SENDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>

#define SENDER_MSG_MAX 256

struct pending_msg {
    uint16_t len;
    char buf[SENDER_MSG_MAX];
};

/*
 * Sends JSON messages to the hub over a Unix SOCK_DGRAM socket. While the hub
 * is unreachable, readings and status messages wait in a ring buffer and are
 * resent in order once it comes back. Heartbeats are never buffered: a stale
 * heartbeat says nothing about whether the process is alive now.
 */
struct sender {
    int fd;
    struct sockaddr_un hub;
    socklen_t hub_len;
    const char *sensor;
    uint64_t next_seq;
    bool hub_down;
    struct pending_msg *ring;
    size_t cap, head, count;
    unsigned long dropped;
};

int sender_init(struct sender *s, const char *hub_path, const char *sensor,
                size_t ring_cap);

/* raw < 0 leaves out the "raw" field; flag == NULL leaves out "flag". */
int sender_reading(struct sender *s, uint64_t seq, const struct timespec *ts,
                   const char *measurement, double value, int decimals,
                   const char *unit, long raw, const char *flag);

/* status is SENSOR_ERR, DEGRADED or RECOVERED; detail may be NULL. */
int sender_status(struct sender *s, uint64_t seq, const char *status, const char *detail);

int sender_heartbeat(struct sender *s, uint64_t seq);

/* Tries to send everything still buffered. 0 when the buffer is empty. */
int sender_flush(struct sender *s);

void sender_close(struct sender *s);

#endif
