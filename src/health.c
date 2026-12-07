#include "health.h"
#include "util.h"

#include <stdio.h>
#include <string.h>

void health_init(struct health *h, struct sender *tx)
{
    memset(h, 0, sizeof *h);
    h->tx = tx;
}

bool health_should_try(const struct health *h, double now)
{
    return !h->failing || now >= h->retry_at;
}

void health_fail(struct health *h, double now, int err, uint64_t seq)
{
    char detail[32];
    snprintf(detail, sizeof detail, "errno=%d", -err);
    h->attempts++;

    if (!h->failing) {
        h->failing = true;
        h->first_err = now;
        h->backoff_s = 1;
        rt_log("SENSOR_ERR errno=%d (%s)", -err, strerror(-err));
        sender_status(h->tx, seq, "read_error", detail);
    } else {
        h->backoff_s *= 2;
        if (h->backoff_s > HEALTH_BACKOFF_MAX_S)
            h->backoff_s = HEALTH_BACKOFF_MAX_S;
        rt_log("SENSOR_ERR retry %lu failed errno=%d (%s), next try in %d s",
               h->attempts, -err, strerror(-err), h->backoff_s);
    }

    if (!h->degraded && now - h->first_err >= HEALTH_DEGRADED_AFTER_S) {
        h->degraded = true;
        /* Local log only: the hub contract has no degraded state. */
        rt_log("DEGRADED after %.0f s of errors", now - h->first_err);
    }
    h->retry_at = now + h->backoff_s;
}

void health_ok(struct health *h, double now, uint64_t seq)
{
    if (!h->failing)
        return;
    char detail[32];
    double gap = now - h->first_err;
    snprintf(detail, sizeof detail, "gap=%.0fs", gap);
    rt_log("RECOVERED after %.0f s (%lu failed attempts)", gap, h->attempts);
    sender_status(h->tx, seq, "recovered", detail);

    h->failing = false;
    h->degraded = false;
    h->backoff_s = 0;
    h->attempts = 0;
}
