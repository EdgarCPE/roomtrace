#ifndef RT_LOOP_H
#define RT_LOOP_H

#include <time.h>

/* Fixed-rate schedule on absolute CLOCK_MONOTONIC deadlines. */
struct ticker {
    struct timespec next;
    long period_ns;
};

void ticker_init(struct ticker *t, long period_ms);

/*
 * Sleeps until the next deadline. Returns how many whole periods were missed
 * (0 normally), or -1 if a signal interrupted the sleep before the deadline.
 * A late tick skips ahead instead of firing a burst of catch-up samples.
 */
int ticker_wait(struct ticker *t);

#endif
