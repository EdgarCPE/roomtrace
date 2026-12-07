/*
 * hub.c - RoomTrace hub: receives sensor readings over a Unix datagram socket.
 *
 * Step 3: receive datagrams, reject empty or oversized ones, parse each with
 * cJSON and reject any that break the contract in roomtrace_msg.h. Print
 * rejects and status messages; readings are logged, not printed (so the
 * journal holds events, not ~110,000 readings a day); heartbeats are only
 * counted.
 * Track each sensor's seq (report lost messages and restarts) and when it was
 * last heard from (report it missing after RT_HEARTBEAT_TIMEOUT_MS, and back
 * when it returns). A sensor never heard from since the hub started is
 * reported missing after STARTUP_GRACE_MS. Shut down cleanly on SIGTERM/SIGINT.
 *
 * Step 4: append readings, status messages and hub events (start, stop, log
 * recovery, sensor missing/back, lost messages, sensor restarts) to the
 * append-only log (rtlog.c), recovering it at startup. Heartbeats and rejects
 * are only counted. The log is fsynced at most every RT_LOG_SYNC_INTERVAL_MS
 * while it has unsynced records, and on shutdown. Each record's payload is
 * {"rx":"<hub receive time>", ...}.
 *
 * Step 5b: every heartbeat interval (default 3600 s) log a hub_heartbeat
 * record: uptime, RSS, cumulative counts (received, rejected, heartbeats,
 * lost, log records appended, fsyncs, write errors) and each sensor's state.
 *
 * Step 5c: if RT_WATCHDOG_FD is set (the supervisor does this), write lines to
 * that fd for the supervisor's watchdog: "alive" at least once a second,
 * "missing <sensor>" and "back <sensor>" when a sensor goes quiet and
 * returns. The fd is non-blocking, so a supervisor that stops reading cannot
 * stall the hub (lines are dropped), and SIGPIPE is ignored, so a closed pipe
 * only turns the watchdog lines off.
 *
 * Log rotation (retention): the log is rotated before it passes log_max_kb,
 * keeping log_keep old files (see rtlog.c); each rotation is printed, and
 * counted in the heartbeat.
 *
 * Usage: hub [socket_path [log_path [heartbeat_seconds [log_max_kb [log_keep]]]]]
 *        (defaults RT_SOCK_PATH, RT_LOG_DEFAULT_PATH, 3600, 16384, 30)
 * Exit codes: 0 clean shutdown, 1 startup failure, 2 runtime failure
 * (including a failed log fsync: after one, Linux may have dropped the
 * unsynced data, so the hub stops and recovers the log on restart).
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include "cJSON.h"
#include "roomtrace_msg.h"
#include "rss.h"
#include "rtlog.h"

#define RT_LOG_DEFAULT_PATH "/var/lib/roomtrace/roomtrace.log"
#define HEARTBEAT_S         3600
#define HEARTBEAT_MAX_S     86400

/* Cumulative counts since this hub process started. */
struct counts {
    unsigned long received, rejected, heartbeats;
    unsigned long long lost;
};

static volatile sig_atomic_t stop_requested;

/* Set when cJSON's malloc fails, so that is not reported as bad JSON. */
static int alloc_failed;

static void *checked_malloc(size_t size)
{
    void *p = malloc(size);

    if (p == NULL)
        alloc_failed = 1;
    return p;
}

/*
 * Valid sensor/measurement/unit combinations from roomtrace_msg.h, with the
 * accepted value range: each part's datasheet operating range.
 */
static const struct {
    const char *sensor, *measurement, *unit;
    double min, max;
} combos[] = {
    { RT_SENSOR_BME280,   RT_MEAS_TEMPERATURE, RT_UNIT_C,   -40.0,     85.0 },
    { RT_SENSOR_BME280,   RT_MEAS_HUMIDITY,    RT_UNIT_RH,    0.0,    100.0 },
    { RT_SENSOR_BME280,   RT_MEAS_PRESSURE,    RT_UNIT_HPA, 300.0,   1100.0 },
    { RT_SENSOR_VEML7700, RT_MEAS_LIGHT,       RT_UNIT_LUX,   0.0, 120000.0 },
};

/* True if s[from..from+count) are digits whose value is in [min, max]. */
static int digits_in_range(const char *s, int from, int count, int min, int max)
{
    int v = 0;

    for (int i = from; i < from + count; i++) {
        if (s[i] < '0' || s[i] > '9')
            return 0;
        v = v * 10 + (s[i] - '0');
    }
    return v >= min && v <= max;
}

/*
 * "YYYY-MM-DDTHH:MM:SS.mmmZ". Any year is accepted: a Pi without network or
 * RTC may boot with a wrong clock, and its readings must not be dropped.
 */
static int valid_timestamp(const char *ts)
{
    return strlen(ts) == RT_TS_LEN &&
           ts[4] == '-' && ts[7] == '-' && ts[10] == 'T' && ts[13] == ':' &&
           ts[16] == ':' && ts[19] == '.' && ts[23] == 'Z' &&
           digits_in_range(ts, 0, 4, 0, 9999) && digits_in_range(ts, 5, 2, 1, 12) &&
           digits_in_range(ts, 8, 2, 1, 31) && digits_in_range(ts, 11, 2, 0, 23) &&
           digits_in_range(ts, 14, 2, 0, 59) && digits_in_range(ts, 17, 2, 0, 59) &&
           digits_in_range(ts, 20, 3, 0, 999);
}

/* The string value of field name, or NULL if it is missing or not a string. */
static const char *get_string(const cJSON *root, const char *name)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name);

    return cJSON_IsString(item) ? item->valuestring : NULL;
}

/* The parts of a valid message that the hub acts on. */
struct message {
    enum { MSG_READING, MSG_HEARTBEAT, MSG_STATUS } type;
    unsigned long long seq;
    size_t sensor;                  /* index into sensors[] */
    char state[16];                 /* status only */
    char detail[RT_DETAIL_MAX + 1]; /* status only, may be empty */
};

/*
 * A sensor never heard from is reported missing this long after the hub
 * starts. Longer than RT_HEARTBEAT_TIMEOUT_MS as a margin: the supervisor
 * ignores a "missing" report for a sensor up less than
 * RT_HEARTBEAT_TIMEOUT_MS, and the hub reports each gap only once, so a
 * report must not arrive before the sensor has been up that long. Sensors
 * start with the hub, or later if a start failed and was retried; one that
 * starts more than STARTUP_GRACE_MS - RT_HEARTBEAT_TIMEOUT_MS after the hub
 * and never speaks is reported but not killed (DEVLOG, OPEN).
 */
#define STARTUP_GRACE_MS (2 * RT_HEARTBEAT_TIMEOUT_MS)

/* Per-sensor tracking: sequence numbers and when it was last heard from. */
static struct sensor {
    const char *name;
    int seen;                    /* a valid message has arrived */
    int missing;                 /* flagged, and nothing heard since */
    unsigned long long next_seq; /* seq expected next */
    struct timespec last;        /* CLOCK_MONOTONIC time of last message
                                    (hub start until one arrives) */
} sensors[] = {
    { .name = RT_SENSOR_BME280 },
    { .name = RT_SENSOR_VEML7700 },
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* Index of s in list, or -1. */
static int find(const char *const *list, size_t n, const char *s)
{
    for (size_t i = 0; i < n; i++)
        if (strcmp(list[i], s) == 0)
            return (int)i;
    return -1;
}

/* True if root has exactly the n fields in names[], plus "detail" if allowed. */
static int has_exact_fields(const cJSON *root, const char *const *names, size_t n,
                            int detail_allowed)
{
    size_t want = n;

    for (size_t i = 0; i < n; i++)
        if (cJSON_GetObjectItemCaseSensitive(root, names[i]) == NULL)
            return 0;
    if (detail_allowed && cJSON_GetObjectItemCaseSensitive(root, "detail") != NULL)
        want++;
    /* Every required name was found, so with this count there are no
     * extra fields and no duplicates. */
    return cJSON_GetArraySize(root) == (int)want;
}

/* Fields of a reading: the type's "measurement", "value", "unit". */
static const char *check_reading(const cJSON *root, const char *sensor)
{
    const char *measurement = get_string(root, "measurement");
    const char *unit = get_string(root, "unit");
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(root, "value");

    if (measurement == NULL || unit == NULL)
        return "measurement and unit must be strings";
    if (!cJSON_IsNumber(value))
        return "value must be a number";
    if (!isfinite(value->valuedouble))
        return "value is not finite";
    for (size_t i = 0; i < COUNT(combos); i++) {
        if (strcmp(sensor, combos[i].sensor) == 0 &&
            strcmp(measurement, combos[i].measurement) == 0 &&
            strcmp(unit, combos[i].unit) == 0) {
            if (value->valuedouble < combos[i].min || value->valuedouble > combos[i].max)
                return "value out of range";
            return NULL;
        }
    }
    return "unknown sensor/measurement/unit combination";
}

/*
 * Returns NULL if buf[0..len) is a valid message per roomtrace_msg.h and
 * fills *msg; otherwise returns the reason it is not valid.
 */
static const char *check_message(const char *buf, size_t len, struct message *msg)
{
    static const char *const types[] = { RT_TYPE_READING, RT_TYPE_HEARTBEAT,
                                         RT_TYPE_STATUS };
    static const char *const sensor_names[] = { RT_SENSOR_BME280, RT_SENSOR_VEML7700 };
    static const char *const states[] = { RT_STATE_OK, RT_STATE_READ_ERROR,
                                          RT_STATE_NOT_FOUND, RT_STATE_RECOVERED };
    static const char *const reading_fields[] = { "type", "seq", "sensor", "timestamp",
                                                  "measurement", "value", "unit" };
    static const char *const heartbeat_fields[] = { "type", "seq", "sensor", "timestamp" };
    static const char *const status_fields[] = { "type", "seq", "sensor", "timestamp",
                                                 "state" };
    const char *why = NULL, *end = NULL;
    const char *type, *sensor, *ts;
    const cJSON *seq;
    cJSON *root;
    int t, k;

    if (memchr(buf, '\0', len) != NULL)
        return "contains a NUL byte";
    if (memchr(buf, '\\', len) != NULL)
        return "contains a backslash";

    alloc_failed = 0;
    root = cJSON_ParseWithLengthOpts(buf, len, &end, 0);
    if (root == NULL)
        return alloc_failed ? "out of memory while parsing" : "not valid JSON";

    if (end != buf + len) {
        why = "text after the JSON object";
        goto done;
    }
    if (!cJSON_IsObject(root)) {
        why = "not a JSON object";
        goto done;
    }
    type = get_string(root, "type");
    t = type == NULL ? -1 : find(types, COUNT(types), type);
    if (t == -1) {
        why = "missing or unknown type";
        goto done;
    }
    if ((t == MSG_READING &&
         !has_exact_fields(root, reading_fields, COUNT(reading_fields), 0)) ||
        (t == MSG_HEARTBEAT &&
         !has_exact_fields(root, heartbeat_fields, COUNT(heartbeat_fields), 0)) ||
        (t == MSG_STATUS &&
         !has_exact_fields(root, status_fields, COUNT(status_fields), 1))) {
        why = "wrong fields for its type";
        goto done;
    }

    sensor = get_string(root, "sensor");
    ts = get_string(root, "timestamp");
    if (sensor == NULL || ts == NULL) {
        why = "sensor and timestamp must be strings";
        goto done;
    }
    seq = cJSON_GetObjectItemCaseSensitive(root, "seq");
    if (!cJSON_IsNumber(seq) || !isfinite(seq->valuedouble) || seq->valuedouble < 0 ||
        seq->valuedouble > (double)RT_SEQ_MAX ||
        floor(seq->valuedouble) != seq->valuedouble) {
        why = "seq must be a whole number from 0 to 2^53-1";
        goto done;
    }
    k = find(sensor_names, COUNT(sensor_names), sensor);
    if (k == -1) {
        why = "unknown sensor";
        goto done;
    }
    if (!valid_timestamp(ts)) {
        why = "bad timestamp";
        goto done;
    }

    msg->type = t;
    msg->seq = (unsigned long long)seq->valuedouble;
    msg->sensor = (size_t)k;
    msg->state[0] = '\0';
    msg->detail[0] = '\0';

    if (t == MSG_READING) {
        why = check_reading(root, sensor);
    } else if (t == MSG_STATUS) {
        const char *state = get_string(root, "state");
        const cJSON *detail = cJSON_GetObjectItemCaseSensitive(root, "detail");

        if (state == NULL || find(states, COUNT(states), state) == -1) {
            why = "unknown state";
            goto done;
        }
        if (detail != NULL &&
            (!cJSON_IsString(detail) || strlen(detail->valuestring) > RT_DETAIL_MAX)) {
            why = "detail must be a string of at most 64 characters";
            goto done;
        }
        /* Lengths checked above, so these copies cannot truncate. */
        memcpy(msg->state, state, strlen(state) + 1);
        if (detail != NULL)
            memcpy(msg->detail, detail->valuestring, strlen(detail->valuestring) + 1);
    }

done:
    cJSON_Delete(root);
    return why;
}

/* Milliseconds from a to b. */
static long long elapsed_ms(const struct timespec *a, const struct timespec *b)
{
    return (long long)(b->tv_sec - a->tv_sec) * 1000 + (b->tv_nsec - a->tv_nsec) / 1000000;
}

/* Watchdog pipe to the supervisor, or -1. */
static int wd_fd = -1;
static unsigned long wd_dropped;

/* Send one line to the supervisor's watchdog, if there is one. */
static void watchdog_send(const char *line)
{
    size_t len = strlen(line);
    ssize_t n;

    if (wd_fd == -1)
        return;
    /* Lines are far shorter than PIPE_BUF, so each write is all or nothing. */
    while ((n = write(wd_fd, line, len)) == -1 && errno == EINTR)
        ;
    if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        wd_dropped++; /* supervisor not reading: drop rather than stall */
        return;
    }
    if (n == -1) {
        fprintf(stderr, "hub: watchdog pipe: %s; no more watchdog lines\n", strerror(errno));
        if (close(wd_fd) == -1)
            fprintf(stderr, "hub: cannot close watchdog pipe: %s\n", strerror(errno));
        wd_fd = -1;
    }
}

/* Take the watchdog fd from RT_WATCHDOG_FD, if set. 0, or -1 if it is bad. */
static int watchdog_open(void)
{
    const char *v = getenv("RT_WATCHDOG_FD");
    char *end;
    long fd;
    int fl;

    if (v == NULL)
        return 0;
    errno = 0;
    fd = strtol(v, &end, 10);
    if (errno != 0 || end == v || *end != '\0' || fd < 3 || fd > 1023) {
        fprintf(stderr, "hub: bad RT_WATCHDOG_FD \"%s\"\n", v);
        return -1;
    }
    fl = fcntl((int)fd, F_GETFL);
    if (fl == -1 || fcntl((int)fd, F_SETFL, fl | O_NONBLOCK) == -1 ||
        fcntl((int)fd, F_SETFD, FD_CLOEXEC) == -1) {
        fprintf(stderr, "hub: cannot use RT_WATCHDOG_FD %ld: %s\n", fd, strerror(errno));
        return -1;
    }
    wd_fd = (int)fd;
    return 0;
}

/* The hub's log. log_broken is set once it must not be used again. */
static struct rt_log hub_log;
static int log_broken;

/* Writes "YYYY-MM-DDTHH:MM:SS.mmmZ" (RT_TS_LEN chars + NUL) into out. */
static int make_timestamp(char out[RT_TS_LEN + 1])
{
    struct timespec now;
    struct tm tm;
    int n;

    if (clock_gettime(CLOCK_REALTIME, &now) == -1)
        return -1;
    if (gmtime_r(&now.tv_sec, &tm) == NULL)
        return -1;
    if (strftime(out, RT_TS_LEN + 1, "%Y-%m-%dT%H:%M:%S", &tm) != 19)
        return -1;
    n = snprintf(out + 19, RT_TS_LEN + 1 - 19, ".%03ldZ", now.tv_nsec / 1000000L);
    return n == 5 ? 0 : -1;
}

/*
 * Append the record {"rx":"<now>",<fields>}, fields formatted like printf.
 * A record that cannot be written is counted and reported, and the hub keeps
 * going; if the log could be left damaged, log_broken is set.
 */
__attribute__((format(printf, 1, 2)))
static void log_record(const char *fmt, ...)
{
    char payload[RT_LOG_PAYLOAD_MAX + 1];
    char ts[RT_TS_LEN + 1];
    va_list ap;
    int h, n;

    if (log_broken)
        return;
    if (make_timestamp(ts) == -1) {
        fprintf(stderr, "hub: cannot make a timestamp for the log\n");
        log_broken = 1;
        return;
    }
    h = snprintf(payload, sizeof payload, "{\"rx\":\"%s\",", ts);
    if (h < 0 || (size_t)h >= sizeof payload) {
        fprintf(stderr, "hub: cannot format a log record\n");
        hub_log.write_errors++;
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(payload + h, sizeof payload - (size_t)h, fmt, ap);
    va_end(ap);
    /* Room for the closing brace, within RT_LOG_PAYLOAD_MAX. */
    if (n < 0 || (size_t)h + (size_t)n + 1 >= sizeof payload) {
        fprintf(stderr, "hub: log record too long\n");
        hub_log.write_errors++;
        return;
    }
    payload[h + n] = '}';
    {
        unsigned long long before = hub_log.rotations;

        if (rt_log_append(&hub_log, payload, (size_t)h + (size_t)n + 1) == -2)
            log_broken = 1;
        if (hub_log.rotations != before)
            printf("hub: log rotated: started a new %s (rotation %llu)\n", hub_log.path,
                   hub_log.rotations);
    }
}

/* Track seq and last-heard time for a valid message; returns messages lost. */
static unsigned long long track(const struct message *msg, const struct timespec *now)
{
    struct sensor *s = &sensors[msg->sensor];
    unsigned long long lost = 0;

    if (s->seen && msg->seq > s->next_seq) {
        lost = msg->seq - s->next_seq;
        printf("hub: %s lost %llu message(s): seq %llu, expected %llu\n", s->name, lost,
               msg->seq, s->next_seq);
        log_record("\"event\":\"messages_lost\",\"sensor\":\"%s\",\"lost\":%llu,"
                   "\"seq\":%llu,\"expected\":%llu", s->name, lost, msg->seq, s->next_seq);
    } else if (s->seen && msg->seq < s->next_seq) {
        printf("hub: %s seq reset to %llu (expected %llu): sensor restarted?\n", s->name,
               msg->seq, s->next_seq);
        log_record("\"event\":\"sensor_restarted\",\"sensor\":\"%s\",\"seq\":%llu,"
                   "\"expected\":%llu", s->name, msg->seq, s->next_seq);
    }
    if (s->missing) {
        long long gap = elapsed_ms(&s->last, now);

        printf("hub: %s back after %lld ms\n", s->name, gap);
        log_record("\"event\":\"sensor_back\",\"sensor\":\"%s\",\"after_ms\":%lld",
                   s->name, gap);
        {
            char line[32];

            snprintf(line, sizeof line, "back %s\n", s->name);
            watchdog_send(line);
        }
    }
    s->seen = 1;
    s->missing = 0;
    s->next_seq = msg->seq + 1;
    s->last = *now;
    return lost;
}

/*
 * Flag each sensor not heard from for RT_HEARTBEAT_TIMEOUT_MS, or, if never
 * heard from, for STARTUP_GRACE_MS since the hub started (once per gap).
 */
static void check_liveness(const struct timespec *now)
{
    for (size_t i = 0; i < COUNT(sensors); i++) {
        struct sensor *s = &sensors[i];
        long long quiet;

        if (s->missing)
            continue;
        quiet = elapsed_ms(&s->last, now);
        if (quiet >= (s->seen ? RT_HEARTBEAT_TIMEOUT_MS : STARTUP_GRACE_MS)) {
            s->missing = 1;
            if (s->seen)
                printf("hub: %s missing: nothing heard for %lld ms\n", s->name, quiet);
            else
                printf("hub: %s missing: nothing heard since the hub started (%lld ms)\n",
                       s->name, quiet);
            log_record("\"event\":\"sensor_missing\",\"sensor\":\"%s\",\"quiet_ms\":%lld,"
                       "\"seen\":%s", s->name, quiet, s->seen ? "true" : "false");
            {
                char line[32];

                snprintf(line, sizeof line, "missing %s\n", s->name);
                watchdog_send(line);
            }
        }
    }
}

/* Log a hub_heartbeat record: uptime, RSS, counts, and each sensor's state. */
static void log_heartbeat(const struct counts *k, const struct timespec *started,
                          const struct timespec *now)
{
    char list[RT_LOG_PAYLOAD_MAX], rss[24];
    size_t used = 0;
    long kb = rt_rss_kb(0);

    for (size_t i = 0; i < COUNT(sensors); i++) {
        const struct sensor *s = &sensors[i];
        char quiet[24];
        int n;

        if (s->seen)
            snprintf(quiet, sizeof quiet, "%lld", elapsed_ms(&s->last, now));
        else
            strcpy(quiet, "null");
        n = snprintf(list + used, sizeof list - used,
                     "%s{\"sensor\":\"%s\",\"seen\":%s,\"missing\":%s,\"quiet_ms\":%s}",
                     i > 0 ? "," : "", s->name, s->seen ? "true" : "false",
                     s->missing ? "true" : "false", quiet);
        if (n < 0 || (size_t)n >= sizeof list - used) {
            fprintf(stderr, "hub: heartbeat record too long\n");
            hub_log.write_errors++;
            return;
        }
        used += (size_t)n;
    }
    if (kb < 0)
        strcpy(rss, "null");
    else
        snprintf(rss, sizeof rss, "%ld", kb);
    printf("hub: heartbeat: received=%lu rss %s kB\n", k->received, rss);
    log_record("\"event\":\"hub_heartbeat\",\"uptime_s\":%lld,\"rss_kb\":%s,"
               "\"received\":%lu,\"rejected\":%lu,\"heartbeats\":%lu,\"lost\":%llu,"
               "\"records\":%llu,\"syncs\":%llu,\"write_errors\":%llu,\"rotations\":%llu,"
               "\"rotate_errors\":%llu,\"sensors\":[%s]",
               elapsed_ms(started, now) / 1000, rss, k->received, k->rejected, k->heartbeats,
               k->lost, hub_log.appended, hub_log.syncs, hub_log.write_errors,
               hub_log.rotations, hub_log.rotate_errors, list);
}

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static void report(const char *what, const char *path)
{
    fprintf(stderr, "hub: %s %s: %s\n", what, path, strerror(errno));
}

static int install_handlers(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = 0; /* no SA_RESTART: a blocked recv() must return EINTR */
    if (sigemptyset(&sa.sa_mask) == -1)
        return -1;
    if (sigaction(SIGTERM, &sa, NULL) == -1 || sigaction(SIGINT, &sa, NULL) == -1)
        return -1;
    /* A closed watchdog pipe must give EPIPE, not kill the hub. */
    sa.sa_handler = SIG_IGN;
    if (sigaction(SIGPIPE, &sa, NULL) == -1)
        return -1;
    return 0;
}

/* Create the directory that holds the socket; an existing one is fine. */
static int make_parent_dir(const char *path)
{
    char dir[sizeof(((struct sockaddr_un *)0)->sun_path)];
    char *slash;

    strcpy(dir, path); /* caller checked the length */
    slash = strrchr(dir, '/');
    if (slash == NULL || slash == dir)
        return 0; /* no parent, or parent is "/" */
    *slash = '\0';
    if (mkdir(dir, 0755) == -1 && errno != EEXIST) {
        report("cannot create directory", dir);
        return -1;
    }
    return 0;
}

static int open_socket(const char *path)
{
    struct sockaddr_un addr;
    struct timeval timeout = { .tv_sec = 1, .tv_usec = 0 };
    int fd;

    if (strlen(path) >= sizeof addr.sun_path) {
        fprintf(stderr, "hub: socket path too long: %s\n", path);
        return -1;
    }
    if (make_parent_dir(path) == -1)
        return -1;
    if (unlink(path) == -1 && errno != ENOENT) { /* stale socket from a crash */
        report("cannot remove old socket", path);
        return -1;
    }

    fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd == -1) {
        report("cannot create socket for", path);
        return -1;
    }
    /* Wake up at least once a second so a stop request is never missed. */
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) == -1) {
        report("cannot set receive timeout on", path);
        goto fail;
    }

    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, strlen(path) + 1);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) == -1) {
        report("cannot bind", path);
        goto fail;
    }
    return fd;

fail:
    if (close(fd) == -1)
        report("cannot close socket for", path);
    return -1;
}

int main(int argc, char *argv[])
{
    const char *path = RT_SOCK_PATH;
    const char *log_path = RT_LOG_DEFAULT_PATH;
    struct rt_log_recovery rec;
    struct timespec last_sync, started, next_heartbeat, last_alive;
    long long interval_ms = HEARTBEAT_S * 1000LL;
    char buf[RT_MSG_MAX + 1];
    cJSON_Hooks hooks = { .malloc_fn = checked_malloc, .free_fn = free };
    struct counts k = { 0 };
    int fd, status = 0;

    long long log_max = RT_LOG_MAX_BYTES_DEFAULT;
    int log_keep = RT_LOG_KEEP_DEFAULT;

    if (argc > 6) {
        fprintf(stderr, "usage: %s [socket_path [log_path [heartbeat_seconds [log_max_kb "
                "[log_keep]]]]]\n", argv[0]);
        return 1;
    }
    if (argc >= 2)
        path = argv[1];
    if (argc >= 3)
        log_path = argv[2];
    if (argc >= 4) {
        char *end;
        long v;

        errno = 0;
        v = strtol(argv[3], &end, 10);
        if (errno != 0 || end == argv[3] || *end != '\0' || v < 1 || v > HEARTBEAT_MAX_S) {
            fprintf(stderr, "hub: heartbeat_seconds must be 1 to %d\n", HEARTBEAT_MAX_S);
            return 1;
        }
        interval_ms = v * 1000LL;
    }
    if (argc >= 5) {
        char *end;
        long v;

        errno = 0;
        v = strtol(argv[4], &end, 10);
        if (errno != 0 || end == argv[4] || *end != '\0' || v < RT_LOG_MAX_BYTES_MIN / 1024 ||
            v > 1048576) {
            fprintf(stderr, "hub: log_max_kb must be %d to 1048576\n",
                    RT_LOG_MAX_BYTES_MIN / 1024);
            return 1;
        }
        log_max = v * 1024LL;
    }
    if (argc == 6) {
        char *end;
        long v;

        errno = 0;
        v = strtol(argv[5], &end, 10);
        if (errno != 0 || end == argv[5] || *end != '\0' || v < 1 || v > RT_LOG_KEEP_MAX) {
            fprintf(stderr, "hub: log_keep must be 1 to %d\n", RT_LOG_KEEP_MAX);
            return 1;
        }
        log_keep = (int)v;
    }
    if (setvbuf(stdout, NULL, _IOLBF, 0) != 0) {
        fprintf(stderr, "hub: cannot set line buffering\n");
        return 1;
    }
    if (install_handlers() == -1) {
        fprintf(stderr, "hub: cannot install signal handlers: %s\n", strerror(errno));
        return 1;
    }
    cJSON_InitHooks(&hooks);
    if (watchdog_open() == -1)
        return 1;

    /* Recover the log before accepting anything new. */
    if (rt_log_open(&hub_log, log_path, (off_t)log_max, log_keep, &rec) == -1)
        return 1;
    printf("hub: log %s: %llu records\n", log_path, rec.records);
    if (rec.cut_bytes > 0)
        printf("hub: log recovered: cut %lld bytes after record %llu, saved to %s.tail\n",
               (long long)rec.cut_bytes, rec.records, log_path);
    if (clock_gettime(CLOCK_MONOTONIC, &started) == -1) {
        fprintf(stderr, "hub: clock_gettime: %s\n", strerror(errno));
        if (rt_log_close(&hub_log) == -1)
            fprintf(stderr, "hub: cannot close the log\n");
        return 1;
    }
    last_sync = started;
    for (size_t i = 0; i < COUNT(sensors); i++)
        sensors[i].last = started; /* the startup grace counts from here */
    next_heartbeat = started;
    next_heartbeat.tv_sec += (time_t)(interval_ms / 1000);
    fd = open_socket(path);
    if (fd == -1) {
        if (rt_log_close(&hub_log) == -1)
            fprintf(stderr, "hub: cannot close the log\n");
        return 1;
    }
    log_record("\"event\":\"hub_start\",\"records\":%llu", rec.records);
    if (rec.cut_bytes > 0)
        log_record("\"event\":\"log_recovered\",\"kept\":%llu,\"cut_bytes\":%lld",
                   rec.records, (long long)rec.cut_bytes);
    printf("hub: listening on %s\n", path);
    watchdog_send("alive\n");
    last_alive = started;

    while (!stop_requested) {
        struct message msg;
        struct timespec now;
        const char *why;
        ssize_t n;

        /* Runs at least once a second (the receive timeout). */
        if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) {
            fprintf(stderr, "hub: clock_gettime: %s\n", strerror(errno));
            status = 2;
            break;
        }
        check_liveness(&now);
        /* Every 500 ms at most, so the gap stays under ~1.5 s (1 s recv timeout). */
        if (elapsed_ms(&last_alive, &now) >= 500) {
            watchdog_send("alive\n");
            last_alive = now;
        }
        if (log_broken) {
            fprintf(stderr, "hub: the log cannot be used safely; stopping\n");
            status = 2;
            break;
        }
        if (hub_log.dirty && elapsed_ms(&last_sync, &now) >= RT_LOG_SYNC_INTERVAL_MS) {
            if (rt_log_sync(&hub_log) == -1) {
                status = 2;
                break;
            }
            last_sync = now;
        }
        if (elapsed_ms(&next_heartbeat, &now) >= 0) {
            log_heartbeat(&k, &started, &now);
            next_heartbeat.tv_sec += (time_t)(interval_ms / 1000);
            if (elapsed_ms(&next_heartbeat, &now) >= 0) { /* fell far behind */
                next_heartbeat = now;
                next_heartbeat.tv_sec += (time_t)(interval_ms / 1000);
            }
        }

        /* MSG_TRUNC: n is the datagram's real length, even if it didn't fit. */
        n = recv(fd, buf, RT_MSG_MAX, MSG_TRUNC);
        if (n == -1) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue; /* signal or 1 s timeout: re-check stop_requested */
            fprintf(stderr, "hub: recv: %s\n", strerror(errno));
            status = 2;
            break;
        }
        if (n == 0) {
            k.rejected++;
            printf("hub: reject empty datagram\n");
            continue;
        }
        if (n > RT_MSG_MAX) {
            k.rejected++;
            printf("hub: reject oversized datagram (%zd bytes)\n", n);
            continue;
        }
        buf[n] = '\0';
        why = check_message(buf, (size_t)n, &msg);
        if (why != NULL) {
            k.rejected++;
            printf("hub: reject invalid message (%s): %s\n", why, buf);
            continue;
        }
        k.received++;
        if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) {
            fprintf(stderr, "hub: clock_gettime: %s\n", strerror(errno));
            status = 2;
            break;
        }
        k.lost += track(&msg, &now);
        if (msg.type != MSG_HEARTBEAT)
            log_record("\"msg\":%s", buf);
        if (msg.type == MSG_STATUS) {
            printf("hub: status %s %s%s%s\n", sensors[msg.sensor].name, msg.state,
                   msg.detail[0] != '\0' ? ": " : "", msg.detail);
        } else if (msg.type == MSG_HEARTBEAT) {
            k.heartbeats++;
        }
    }

    if (wd_fd != -1 && close(wd_fd) == -1) {
        fprintf(stderr, "hub: cannot close watchdog pipe: %s\n", strerror(errno));
        status = 2;
    }
    if (wd_dropped > 0)
        printf("hub: %lu watchdog lines dropped (supervisor not reading)\n", wd_dropped);
    if (close(fd) == -1) {
        report("cannot close socket for", path);
        status = 2;
    }
    if (unlink(path) == -1) {
        report("cannot remove socket", path);
        status = 2;
    }
    printf("hub: shutdown received=%lu rejected=%lu heartbeats=%lu lost=%llu\n",
           k.received, k.rejected, k.heartbeats, k.lost);
    log_record("\"event\":\"hub_stop\",\"received\":%lu,\"rejected\":%lu,"
               "\"heartbeats\":%lu,\"lost\":%llu,\"exit\":%d",
               k.received, k.rejected, k.heartbeats, k.lost, status);
    if (log_broken)
        status = 2;
    if (rt_log_close(&hub_log) == -1)
        status = 2;
    printf("hub: log records=%llu syncs=%llu write_errors=%llu\n", hub_log.appended,
           hub_log.syncs, hub_log.write_errors);
    if (fflush(stdout) == EOF)
        status = 2;
    return status;
}
