#include "loop.h"

#include <errno.h>

#define NS_PER_S 1000000000L

static void add_ns(struct timespec *ts, long ns)
{
    ts->tv_nsec += ns;
    while (ts->tv_nsec >= NS_PER_S) {
        ts->tv_nsec -= NS_PER_S;
        ts->tv_sec++;
    }
}

static int before_or_equal(const struct timespec *a, const struct timespec *b)
{
    return a->tv_sec < b->tv_sec || (a->tv_sec == b->tv_sec && a->tv_nsec <= b->tv_nsec);
}

void ticker_init(struct ticker *t, long period_ms)
{
    t->period_ns = period_ms * 1000000L;
    clock_gettime(CLOCK_MONOTONIC, &t->next);
    add_ns(&t->next, t->period_ns);
}

int ticker_wait(struct ticker *t)
{
    int r = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t->next, NULL);
    if (r == EINTR)
        return -1;

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);

    int missed = 0;
    add_ns(&t->next, t->period_ns);
    while (before_or_equal(&t->next, &now)) {
        add_ns(&t->next, t->period_ns);
        missed++;
    }
    return missed;
}
