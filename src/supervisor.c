/*
 * supervisor.c - RoomTrace supervisor (mechanism E).
 *
 * Step 5a: start each child, restart any child that exits, and on
 * SIGTERM/SIGINT stop them all before exiting.
 *   - Restart backoff: 1 s, doubling to at most 60 s; back to 1 s once a
 *     child has stayed up for 60 s.
 *   - Shutdown: SIGTERM to every child, SIGKILL to any still running after
 *     STOP_GRACE_MS, then reap them all.
 *   - Each child gets PR_SET_PDEATHSIG(SIGTERM), so if the supervisor dies
 *     (even kill -9) its children stop too: no orphans.
 *   - Signals are blocked except inside pselect(), so a child exit or stop
 *     request is never missed between checking the flags and sleeping.
 *   - Events go to the supervisor's own append-only log (rtlog.c), fsynced
 *     after every record (they are rare). If the log fails, supervision
 *     continues and the exit code becomes 2.
 *
 * Step 5b: every interval (default 3600 s, -i to change) log a heartbeat
 * record: the supervisor's uptime, RSS, and total child exits and restarts,
 * and for each child its pid, whether it is up, uptime, starts, and RSS.
 * supervisor_stop also records the totals.
 *
 * Usage: supervisor [-i seconds] <log_path> <name>=<command> [<name>=<command> ...]
 *   name: 1-15 of [a-z0-9_], unique. command: program and arguments,
 *   separated by single spaces (no quoting); the program is found on PATH
 *   if it has no slash.
 *   Example: supervisor /var/lib/roomtrace/supervisor.log "hub=build/hub"
 * Exit codes: 0 clean shutdown, 1 startup failure, 2 runtime failure.
 */

#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "roomtrace_msg.h"
#include "rss.h"
#include "rtlog.h"

#define MAX_CHILDREN   4     /* a heartbeat record must fit in one log record */
#define HEARTBEAT_S    3600  /* default heartbeat interval */
#define HEARTBEAT_MAX_S 86400
#define MAX_ARGS       16
#define CMD_MAX        512
#define NAME_MAX_LEN   15
#define BACKOFF_MIN_MS 1000
#define BACKOFF_MAX_MS 60000
#define STABLE_MS      60000 /* uptime after which backoff resets */
#define STOP_GRACE_MS  5000  /* SIGTERM to SIGKILL on shutdown */

struct child {
    char name[NAME_MAX_LEN + 1];
    char cmd[CMD_MAX];            /* split in place; argv points into it */
    char *argv[MAX_ARGS + 1];
    pid_t pid;                    /* 0 while not running */
    struct timespec started;      /* CLOCK_MONOTONIC */
    struct timespec restart_at;   /* when to start it again, if not running */
    long long backoff_ms;         /* delay before the next restart */
    unsigned long starts;
};

static struct child children[MAX_CHILDREN];
static size_t nchildren;
static pid_t self_pid;
static sigset_t run_mask;         /* mask to restore in children */

static struct rt_log sup_log;
static int log_broken;

static struct timespec sup_started;  /* CLOCK_MONOTONIC */
static unsigned long total_exits, total_restarts;

static volatile sig_atomic_t stop_requested, child_exited;

static void on_stop(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static void on_child(int sig)
{
    (void)sig;
    child_exited = 1;
}

static long long elapsed_ms(const struct timespec *a, const struct timespec *b)
{
    return (long long)(b->tv_sec - a->tv_sec) * 1000 + (b->tv_nsec - a->tv_nsec) / 1000000;
}

static struct timespec add_ms(struct timespec t, long long ms)
{
    t.tv_sec += (time_t)(ms / 1000);
    t.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (t.tv_nsec >= 1000000000L) {
        t.tv_sec++;
        t.tv_nsec -= 1000000000L;
    }
    return t;
}

static int now_mono(struct timespec *t)
{
    if (clock_gettime(CLOCK_MONOTONIC, t) == -1) {
        fprintf(stderr, "supervisor: clock_gettime: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}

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

/* Stop logging (but keep supervising) after a log failure. */
static void break_log(const char *why)
{
    if (!log_broken)
        fprintf(stderr, "supervisor: %s; no more log records\n", why);
    log_broken = 1;
}

/* Append {"t":"<now>",<fields>} to the supervisor log and fsync it. */
__attribute__((format(printf, 1, 2)))
static void log_event(const char *fmt, ...)
{
    char payload[RT_LOG_PAYLOAD_MAX + 1];
    char ts[RT_TS_LEN + 1];
    va_list ap;
    int h, n;

    if (log_broken)
        return;
    if (make_timestamp(ts) == -1) {
        break_log("cannot make a timestamp");
        return;
    }
    h = snprintf(payload, sizeof payload, "{\"t\":\"%s\",", ts);
    if (h < 0 || (size_t)h >= sizeof payload) {
        break_log("cannot format a log record");
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(payload + h, sizeof payload - (size_t)h, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)h + (size_t)n + 1 >= sizeof payload) {
        fprintf(stderr, "supervisor: log record too long\n");
        sup_log.write_errors++;
        return;
    }
    payload[h + n] = '}';
    switch (rt_log_append(&sup_log, payload, (size_t)h + (size_t)n + 1)) {
    case 0:
        if (rt_log_sync(&sup_log) == -1)
            break_log("log fsync failed");
        break;
    case -2:
        break_log("log damaged by a failed write");
        break;
    default:
        break; /* this record was not written; rtlog counted and reported it */
    }
}

/* Parse "<name>=<command>" into c. 0 or -1 (reported). */
static int parse_child(const char *spec, struct child *c)
{
    const char *eq = strchr(spec, '=');
    size_t namelen = eq == NULL ? 0 : (size_t)(eq - spec);
    char *save = NULL, *tok;
    size_t argc = 0;

    if (eq == NULL || namelen == 0 || namelen > NAME_MAX_LEN) {
        fprintf(stderr, "supervisor: bad child \"%s\": want <name>=<command>, name 1-%d chars\n",
                spec, NAME_MAX_LEN);
        return -1;
    }
    for (size_t i = 0; i < namelen; i++) {
        char ch = spec[i];

        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) {
            fprintf(stderr, "supervisor: bad child name in \"%s\": use a-z, 0-9, _\n", spec);
            return -1;
        }
    }
    memcpy(c->name, spec, namelen);
    c->name[namelen] = '\0';
    if (strlen(eq + 1) >= sizeof c->cmd) {
        fprintf(stderr, "supervisor: command for %s is too long\n", c->name);
        return -1;
    }
    strcpy(c->cmd, eq + 1);
    for (tok = strtok_r(c->cmd, " ", &save); tok != NULL; tok = strtok_r(NULL, " ", &save)) {
        if (argc == MAX_ARGS) {
            fprintf(stderr, "supervisor: command for %s has over %d words\n", c->name, MAX_ARGS);
            return -1;
        }
        c->argv[argc++] = tok;
    }
    if (argc == 0) {
        fprintf(stderr, "supervisor: empty command for %s\n", c->name);
        return -1;
    }
    c->argv[argc] = NULL;
    c->backoff_ms = BACKOFF_MIN_MS;
    return 0;
}

/* Runs in the forked child: set up and exec. Never returns. */
static void exec_child(const struct child *c)
{
    if (sigprocmask(SIG_SETMASK, &run_mask, NULL) == -1)
        _exit(126);
    /* Stop when the supervisor dies; if it already has, do not start. */
    if (prctl(PR_SET_PDEATHSIG, SIGTERM) == -1 || getppid() != self_pid)
        _exit(126);
    execvp(c->argv[0], c->argv);
    fprintf(stderr, "supervisor: cannot run %s (%s): %s\n", c->name, c->argv[0],
            strerror(errno));
    _exit(127);
}

/* Schedule the next start of c after its backoff, and grow the backoff. */
static void schedule_restart(struct child *c, const struct timespec *now)
{
    long long delay = c->backoff_ms;

    c->restart_at = add_ms(*now, delay);
    c->backoff_ms = delay * 2 > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : delay * 2;
    printf("supervisor: restarting %s in %lld ms\n", c->name, delay);
    log_event("\"event\":\"restart_scheduled\",\"child\":\"%s\",\"delay_ms\":%lld",
              c->name, delay);
}

static void start_child(struct child *c, const struct timespec *now)
{
    pid_t pid;

    if (fflush(stdout) == EOF) /* so the child does not inherit buffered output */
        fprintf(stderr, "supervisor: cannot flush stdout: %s\n", strerror(errno));
    pid = fork();
    if (pid == -1) {
        fprintf(stderr, "supervisor: cannot start %s: fork: %s\n", c->name, strerror(errno));
        log_event("\"event\":\"start_failed\",\"child\":\"%s\",\"errno\":%d", c->name, errno);
        schedule_restart(c, now);
        return;
    }
    if (pid == 0)
        exec_child(c);
    c->pid = pid;
    c->started = *now;
    c->starts++;
    if (c->starts > 1)
        total_restarts++;
    printf("supervisor: started %s (pid %ld)\n", c->name, (long)pid);
    log_event("\"event\":\"child_start\",\"child\":\"%s\",\"pid\":%ld,\"start\":%lu",
              c->name, (long)pid, c->starts);
}

/* Log how child c (pid) ended, given its wait status. */
static void log_exit(const struct child *c, pid_t pid, int st, const struct timespec *now)
{
    long long up = elapsed_ms(&c->started, now);

    total_exits++;
    if (WIFEXITED(st)) {
        printf("supervisor: %s (pid %ld) exited with code %d after %lld ms\n", c->name,
               (long)pid, WEXITSTATUS(st), up);
        log_event("\"event\":\"child_exit\",\"child\":\"%s\",\"pid\":%ld,\"exit\":%d,"
                  "\"uptime_ms\":%lld", c->name, (long)pid, WEXITSTATUS(st), up);
    } else {
        int sig = WIFSIGNALED(st) ? WTERMSIG(st) : 0;

        printf("supervisor: %s (pid %ld) was killed by signal %d after %lld ms\n", c->name,
               (long)pid, sig, up);
        log_event("\"event\":\"child_exit\",\"child\":\"%s\",\"pid\":%ld,\"signal\":%d,"
                  "\"uptime_ms\":%lld", c->name, (long)pid, sig, up);
    }
}

/* Write "null" or the number into out (RSS of -1 means unknown). */
static void rss_text(long kb, char out[24])
{
    if (kb < 0)
        strcpy(out, "null");
    else
        snprintf(out, 24, "%ld", kb);
}

/* Log a heartbeat record: liveness, uptime, starts and RSS of everything. */
static void log_heartbeat(const struct timespec *now)
{
    char kids[RT_LOG_PAYLOAD_MAX], rss[24];
    size_t used = 0, up = 0;
    long self_kb = rt_rss_kb(0);

    for (size_t i = 0; i < nchildren; i++) {
        const struct child *c = &children[i];
        int n;

        rss_text(c->pid != 0 ? rt_rss_kb(c->pid) : -1, rss);
        n = snprintf(kids + used, sizeof kids - used,
                     "%s{\"name\":\"%s\",\"pid\":%ld,\"up\":%s,\"uptime_s\":%lld,"
                     "\"starts\":%lu,\"rss_kb\":%s}",
                     i > 0 ? "," : "", c->name, (long)c->pid, c->pid != 0 ? "true" : "false",
                     c->pid != 0 ? elapsed_ms(&c->started, now) / 1000 : 0, c->starts, rss);
        if (n < 0 || (size_t)n >= sizeof kids - used) {
            fprintf(stderr, "supervisor: heartbeat record too long\n");
            sup_log.write_errors++;
            return;
        }
        used += (size_t)n;
        if (c->pid != 0)
            up++;
    }
    rss_text(self_kb, rss);
    printf("supervisor: heartbeat: %zu of %zu children up, rss %s kB\n", up, nchildren, rss);
    log_event("\"event\":\"heartbeat\",\"uptime_s\":%lld,\"rss_kb\":%s,\"exits\":%lu,"
              "\"restarts\":%lu,\"children\":[%s]",
              elapsed_ms(&sup_started, now) / 1000, rss, total_exits, total_restarts, kids);
}

static struct child *find_child(pid_t pid)
{
    for (size_t i = 0; i < nchildren; i++)
        if (children[i].pid == pid)
            return &children[i];
    return NULL;
}

/* Reap every exited child; unless stopping, schedule its restart. 0 or -1. */
static int reap(const struct timespec *now, int stopping)
{
    for (;;) {
        int st;
        pid_t pid = waitpid(-1, &st, WNOHANG);
        struct child *c;

        if (pid == 0)
            return 0;
        if (pid == -1) {
            if (errno == EINTR)
                continue;
            if (errno == ECHILD)
                return 0;
            fprintf(stderr, "supervisor: waitpid: %s\n", strerror(errno));
            return -1;
        }
        c = find_child(pid);
        if (c == NULL) {
            fprintf(stderr, "supervisor: reaped unknown pid %ld\n", (long)pid);
            continue;
        }
        log_exit(c, pid, st, now);
        if (!stopping && elapsed_ms(&c->started, now) >= STABLE_MS)
            c->backoff_ms = BACKOFF_MIN_MS;
        c->pid = 0;
        if (!stopping)
            schedule_restart(c, now);
    }
}

static size_t running(void)
{
    size_t n = 0;

    for (size_t i = 0; i < nchildren; i++)
        if (children[i].pid != 0)
            n++;
    return n;
}

/* Sleep until a signal arrives or timeout_ms passes, with signals unblocked. */
static int wait_for_event(long long timeout_ms)
{
    struct timespec ts = { .tv_sec = (time_t)(timeout_ms / 1000),
                           .tv_nsec = (long)(timeout_ms % 1000) * 1000000L };

    if (pselect(0, NULL, NULL, NULL, &ts, &run_mask) == -1 && errno != EINTR) {
        fprintf(stderr, "supervisor: pselect: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}

/* Stop every running child: SIGTERM, then SIGKILL after STOP_GRACE_MS. */
static int stop_children(void)
{
    struct timespec now, deadline;
    unsigned killed = 0;
    int rc = 0;

    if (now_mono(&now) == -1)
        return -1;
    printf("supervisor: stopping %zu children\n", running());
    log_event("\"event\":\"stopping\",\"running\":%zu", running());
    for (size_t i = 0; i < nchildren; i++)
        if (children[i].pid != 0 && kill(children[i].pid, SIGTERM) == -1 && errno != ESRCH)
            fprintf(stderr, "supervisor: cannot signal %s: %s\n", children[i].name,
                    strerror(errno));
    deadline = add_ms(now, STOP_GRACE_MS);

    while (running() > 0) {
        long long left;

        if (now_mono(&now) == -1)
            return -1;
        child_exited = 0;
        if (reap(&now, 1) == -1)
            return -1;
        if (running() == 0)
            break;
        left = elapsed_ms(&now, &deadline);
        if (left <= 0) {
            for (size_t i = 0; i < nchildren; i++) {
                struct child *c = &children[i];
                int st;
                pid_t r;

                if (c->pid == 0)
                    continue;
                printf("supervisor: killing %s (pid %ld): still running after %d ms\n",
                       c->name, (long)c->pid, STOP_GRACE_MS);
                log_event("\"event\":\"child_kill\",\"child\":\"%s\",\"pid\":%ld",
                          c->name, (long)c->pid);
                if (kill(c->pid, SIGKILL) == -1 && errno != ESRCH)
                    fprintf(stderr, "supervisor: cannot kill %s: %s\n", c->name,
                            strerror(errno));
                while ((r = waitpid(c->pid, &st, 0)) == -1 && errno == EINTR)
                    ;
                if (r == -1) {
                    fprintf(stderr, "supervisor: waitpid %s: %s\n", c->name, strerror(errno));
                    rc = -1;
                } else {
                    if (now_mono(&now) == -1)
                        return -1;
                    log_exit(c, r, st, &now);
                }
                c->pid = 0;
                killed++;
            }
            break;
        }
        if (!child_exited && wait_for_event(left) == -1)
            return -1;
    }
    printf("supervisor: stopped (killed %u)\n", killed);
    log_event("\"event\":\"supervisor_stop\",\"killed\":%u,\"exits\":%lu,\"restarts\":%lu",
              killed, total_exits, total_restarts);
    return rc;
}

static int install_handlers(sigset_t *old)
{
    struct sigaction sa;
    sigset_t block;

    if (sigemptyset(&block) == -1 || sigaddset(&block, SIGCHLD) == -1 ||
        sigaddset(&block, SIGTERM) == -1 || sigaddset(&block, SIGINT) == -1)
        return -1;
    if (sigprocmask(SIG_BLOCK, &block, old) == -1)
        return -1;

    memset(&sa, 0, sizeof sa);
    if (sigemptyset(&sa.sa_mask) == -1)
        return -1;
    sa.sa_handler = on_stop;
    if (sigaction(SIGTERM, &sa, NULL) == -1 || sigaction(SIGINT, &sa, NULL) == -1)
        return -1;
    sa.sa_handler = on_child;
    sa.sa_flags = SA_NOCLDSTOP;
    if (sigaction(SIGCHLD, &sa, NULL) == -1)
        return -1;
    return 0;
}

int main(int argc, char *argv[])
{
    struct rt_log_recovery rec;
    struct timespec next_heartbeat;
    long long interval_ms = HEARTBEAT_S * 1000LL;
    const char *prog = argv[0];
    int status = 0;

    if (argc >= 2 && strcmp(argv[1], "-i") == 0) {
        char *end;
        long v;

        errno = 0;
        v = argc >= 3 ? strtol(argv[2], &end, 10) : 0;
        if (argc < 3 || errno != 0 || end == argv[2] || *end != '\0' || v < 1 ||
            v > HEARTBEAT_MAX_S) {
            fprintf(stderr, "supervisor: -i wants seconds from 1 to %d\n", HEARTBEAT_MAX_S);
            return 1;
        }
        interval_ms = v * 1000LL;
        argv += 2;
        argc -= 2;
    }
    if (argc < 3 || argc - 2 > MAX_CHILDREN) {
        fprintf(stderr,
                "usage: %s [-i seconds] <log_path> <name>=<command> ... (1-%d children)\n",
                prog, MAX_CHILDREN);
        return 1;
    }
    for (int i = 2; i < argc; i++) {
        struct child *c = &children[nchildren];

        if (parse_child(argv[i], c) == -1)
            return 1;
        for (size_t j = 0; j < nchildren; j++) {
            if (strcmp(children[j].name, c->name) == 0) {
                fprintf(stderr, "supervisor: child name %s used twice\n", c->name);
                return 1;
            }
        }
        nchildren++;
    }
    if (setvbuf(stdout, NULL, _IOLBF, 0) != 0) {
        fprintf(stderr, "supervisor: cannot set line buffering\n");
        return 1;
    }
    if (rt_log_open(&sup_log, argv[1], &rec) == -1)
        return 1;
    self_pid = getpid();
    if (install_handlers(&run_mask) == -1) {
        fprintf(stderr, "supervisor: cannot set up signals: %s\n", strerror(errno));
        if (rt_log_close(&sup_log) == -1)
            fprintf(stderr, "supervisor: cannot close the log\n");
        return 1;
    }
    if (now_mono(&sup_started) == -1) {
        if (rt_log_close(&sup_log) == -1)
            fprintf(stderr, "supervisor: cannot close the log\n");
        return 1;
    }
    next_heartbeat = add_ms(sup_started, interval_ms);
    printf("supervisor: log %s: %llu records\n", argv[1], rec.records);
    log_event("\"event\":\"supervisor_start\",\"pid\":%ld,\"children\":%zu", (long)self_pid,
              nchildren);
    if (rec.cut_bytes > 0)
        log_event("\"event\":\"log_recovered\",\"kept\":%llu,\"cut_bytes\":%lld", rec.records,
                  (long long)rec.cut_bytes);

    while (!stop_requested) {
        struct timespec now;
        long long timeout = 1000;

        if (now_mono(&now) == -1) {
            status = 2;
            break;
        }
        child_exited = 0;
        if (reap(&now, 0) == -1) {
            status = 2;
            break;
        }
        for (size_t i = 0; i < nchildren; i++) {
            struct child *c = &children[i];

            if (c->pid != 0)
                continue;
            /* restart_at starts zeroed, so every child starts at once. */
            if (elapsed_ms(&now, &c->restart_at) <= 0)
                start_child(c, &now);
            if (c->pid == 0) { /* waiting to restart */
                long long left = elapsed_ms(&now, &c->restart_at);

                if (left < timeout)
                    timeout = left < 0 ? 0 : left;
            }
        }
        if (elapsed_ms(&now, &next_heartbeat) <= 0) {
            log_heartbeat(&now);
            next_heartbeat = add_ms(next_heartbeat, interval_ms);
            if (elapsed_ms(&now, &next_heartbeat) <= 0) /* fell far behind */
                next_heartbeat = add_ms(now, interval_ms);
        }
        if (elapsed_ms(&now, &next_heartbeat) < timeout)
            timeout = elapsed_ms(&now, &next_heartbeat);
        if (!child_exited && !stop_requested && wait_for_event(timeout) == -1) {
            status = 2;
            break;
        }
    }

    if (stop_children() == -1)
        status = 2;
    if (rt_log_close(&sup_log) == -1 || log_broken)
        status = 2;
    if (fflush(stdout) == EOF)
        status = 2;
    return status;
}
