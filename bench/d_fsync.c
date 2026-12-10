/*
 * d_fsync.c - Mechanism D benchmark: periodic fsync (the hub's policy) versus
 * fsync after every record, using the production log writer (src/rtlog.c)
 * unchanged.
 *
 * Usage: d_fsync POLICY RATE COUNT LOGPATH
 *   POLICY  periodic  fsync when dirty and >= RT_LOG_SYNC_INTERVAL_MS since the
 *                     last fsync, checked after each record and before each
 *                     sleep, as hub.c's main loop does
 *           record    fsync after every record
 *   RATE    records per second, paced on an absolute CLOCK_MONOTONIC schedule;
 *           0 = as fast as possible
 *   COUNT   records to write
 *   LOGPATH a new file (must not exist), on the filesystem being measured
 *
 * Each record is a 180-byte reading payload, close to the 177-181 bytes of most soak log records.
 * Prints one CSV line (header with --header):
 *   policy,rate,count,wall_s,records_per_s,syncs,cpu_user_s,cpu_sys_s,cpu_pct,
 *   block_p50_ms,block_p99_ms,block_max_ms,durable_p50_ms,durable_p99_ms,durable_max_ms
 * block   = time the writer was blocked for that record (append + any fsync it ran)
 * durable = time from the start of the append to the end of the fsync covering it
 * Exit 0 ok, 1 log error, 2 usage.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>

#include "rtlog.h"

static double now_s(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) == -1) {
        perror("clock_gettime");
        exit(1);
    }
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void sleep_until(double when)
{
    double d = when - now_s();
    if (d <= 0)
        return;
    struct timespec ts = { (time_t)d, (long)((d - (double)(time_t)d) * 1e9) };
    while (nanosleep(&ts, &ts) == -1) {
        if (errno != EINTR) {
            perror("nanosleep");
            exit(1);
        }
    }
}

static int cmp(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* Linear-interpolated percentile of a sorted array, in ms. */
static double pct(const double *v, size_t n, double p)
{
    double k = (double)(n - 1) * p / 100.0;
    size_t f = (size_t)k, c = f + 1 < n ? f + 1 : f;
    return (v[f] + (v[c] - v[f]) * (k - (double)f)) * 1000.0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--header") == 0) {
        puts("policy,rate,count,wall_s,records_per_s,syncs,cpu_user_s,cpu_sys_s,cpu_pct,"
             "block_p50_ms,block_p99_ms,block_max_ms,durable_p50_ms,durable_p99_ms,durable_max_ms");
        return 0;
    }
    if (argc != 5) {
        fprintf(stderr, "usage: %s periodic|record RATE COUNT LOGPATH | --header\n", argv[0]);
        return 2;
    }
    int per_record;
    if (strcmp(argv[1], "record") == 0)
        per_record = 1;
    else if (strcmp(argv[1], "periodic") == 0)
        per_record = 0;
    else {
        fprintf(stderr, "policy must be periodic or record\n");
        return 2;
    }
    char *end;
    double rate = strtod(argv[2], &end);
    if (*end != '\0' || rate < 0) {
        fprintf(stderr, "bad rate\n");
        return 2;
    }
    long count = strtol(argv[3], &end, 10);
    if (*end != '\0' || count < 1 || count > 10000000) {
        fprintf(stderr, "bad count\n");
        return 2;
    }
    const char *path = argv[4];
    struct stat st;
    if (stat(path, &st) == 0) {
        fprintf(stderr, "%s exists; give a new file\n", path);
        return 2;
    }

    double *start = malloc(sizeof(double) * (size_t)count);
    double *block = malloc(sizeof(double) * (size_t)count);
    double *durable = malloc(sizeof(double) * (size_t)count);
    if (!start || !block || !durable) {
        perror("malloc");
        return 1;
    }

    struct rt_log log;
    struct rt_log_recovery rec;
    if (rt_log_open(&log, path, 0, 1, &rec) == -1)   /* no rotation */
        return 1;

    struct rusage r0, r1;
    if (getrusage(RUSAGE_SELF, &r0) == -1) {
        perror("getrusage");
        return 1;
    }
    double t0 = now_s(), last_sync = t0;
    long first_unsynced = 0;   /* records [first_unsynced, i) are not yet durable */
    char payload[256];

    for (long i = 0; i < count; i++) {
        if (rate > 0) {
            double due = t0 + (double)i / rate;
            /* The hub checks its sync timer on every loop pass, idle ones too. */
            while (!per_record && log.dirty && now_s() < due && now_s() - last_sync < 1.0)
                sleep_until(due < last_sync + 1.0 ? due : last_sync + 1.0);
            if (!per_record && log.dirty && now_s() - last_sync >= RT_LOG_SYNC_INTERVAL_MS / 1000.0) {
                if (rt_log_sync(&log) == -1)
                    return 1;
                last_sync = now_s();
                for (long j = first_unsynced; j < i; j++)
                    durable[j] = last_sync - start[j];
                first_unsynced = i;
            }
            sleep_until(due);
        }
        int n = snprintf(payload, sizeof payload,
                         "{\"rx\":\"2026-12-09T23:43:55.471Z\",\"msg\":{\"type\":\"reading\","
                         "\"sensor\":\"veml7700\",\"seq\":%09ld,\"timestamp\":\"2026-12-09T23:43:55.471Z\","
                         "\"measurement\":\"light\",\"value\":0.0,\"unit\":\"lux\"}}", i);
        if (n < 0 || (size_t)n >= sizeof payload)
            return 1;
        start[i] = now_s();
        if (rt_log_append(&log, payload, (size_t)n) != 0)
            return 1;
        if (per_record || now_s() - last_sync >= RT_LOG_SYNC_INTERVAL_MS / 1000.0) {
            if (rt_log_sync(&log) == -1)
                return 1;
            last_sync = now_s();
            for (long j = first_unsynced; j <= i; j++)
                durable[j] = last_sync - start[j];
            first_unsynced = i + 1;
        }
        block[i] = now_s() - start[i];
    }
    if (rt_log_sync(&log) == -1)   /* the final partial second, as at hub shutdown */
        return 1;
    double t1 = now_s();
    for (long j = first_unsynced; j < count; j++)
        durable[j] = t1 - start[j];
    unsigned long long syncs = log.syncs;
    if (getrusage(RUSAGE_SELF, &r1) == -1) {
        perror("getrusage");
        return 1;
    }
    if (rt_log_close(&log) == -1)
        return 1;

    double us = (double)(r1.ru_utime.tv_sec - r0.ru_utime.tv_sec) +
                (double)(r1.ru_utime.tv_usec - r0.ru_utime.tv_usec) / 1e6;
    double sy = (double)(r1.ru_stime.tv_sec - r0.ru_stime.tv_sec) +
                (double)(r1.ru_stime.tv_usec - r0.ru_stime.tv_usec) / 1e6;
    double wall = t1 - t0;
    size_t n = (size_t)count;
    qsort(block, n, sizeof *block, cmp);
    qsort(durable, n, sizeof *durable, cmp);
    printf("%s,%g,%ld,%.3f,%.1f,%llu,%.3f,%.3f,%.2f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\n",
           per_record ? "record" : "periodic", rate, count, wall, (double)count / wall, syncs,
           us, sy, 100.0 * (us + sy) / wall,
           pct(block, n, 50), pct(block, n, 99), block[n - 1] * 1000.0,
           pct(durable, n, 50), pct(durable, n, 99), durable[n - 1] * 1000.0);
    free(start);
    free(block);
    free(durable);
    return 0;
}
