#ifndef RT_HEALTH_H
#define RT_HEALTH_H

#include <stdbool.h>
#include <stdint.h>

#include "sender.h"

#define HEALTH_BACKOFF_MAX_S   30
#define HEALTH_DEGRADED_AFTER_S 30

/*
 * Tracks read failures for one sensor. The process never exits on a bad read:
 * it reports SENSOR_ERR, retries with backoff (1, 2, 4 ... 30 s), marks the
 * sensor DEGRADED after 30 s of failures, and reports RECOVERED when a read
 * works again. Every change goes to stderr and to the hub as a status message.
 */
struct health {
    struct sender *tx;
    bool failing;
    bool degraded;
    double first_err;
    double retry_at;
    int backoff_s;
    unsigned long attempts;   /* failed attempts in the current outage */
};

void health_init(struct health *h, struct sender *tx);
bool health_should_try(const struct health *h, double now);
void health_fail(struct health *h, double now, int err, uint64_t seq);
void health_ok(struct health *h, double now, uint64_t seq);

#endif
