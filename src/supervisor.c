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
 * Step 5c: watchdog. The child named "hub" gets the write end of a pipe as
 * fd 3 (RT_WATCHDOG_FD=3 in its environment) and writes lines to it:
 *   "alive"           at least once a second
 *   "missing <name>"  a sensor has been quiet for RT_HEARTBEAT_TIMEOUT_MS
 *   "back <name>"     it has been heard from again
 * If no line arrives for the watchdog timeout (-w, default 10 s; a new hub
 * gets the startup grace, -g, default 120 s, so log recovery has time), the
 * hub is hung: SIGKILL it (a hung process cannot be trusted to handle
 * SIGTERM) and the normal restart follows. On "missing <name>", SIGKILL the
 * child with that name if it has been up for at least
 * RT_HEARTBEAT_TIMEOUT_MS. If it is younger, the report is kept, and the
 * child is killed once it has been up that long, unless "back <name>"
 * arrives first, the child exits, or the hub that sent the report goes
 * away (a new hub never sends "back" for a sensor it never flagged). The
 * hub reports each gap only once, so without this a sensor that starts
 * late and never speaks would never be killed. A sensor must therefore
 * send within RT_HEARTBEAT_TIMEOUT_MS of starting.
 * Sensor children must be named as the hub names them (bme280, veml7700).
 *
 * Usage: supervisor [-i seconds] [-w seconds] [-g seconds] <log_path>
 *                   <name>=<command> [<name>=<command> ...]
 *   name: 1-15 of [a-z0-9_], unique. command: program and arguments,
 *   separated by single spaces (no quoting); the program is found on PATH
 *   if it has no slash.
 *   Example: supervisor /var/lib/roomtrace/supervisor.log "hub=build/hub"
 * Exit codes: 0 clean shutdown, 1 startup failure, 2 runtime failure.
 */

#include <errno.h>
#include <fcntl.h>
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
#define WATCHDOG_S     10    /* default: hub silent this long is hung */
#define GRACE_S        120   /* default: time for a new hub's first line */
#define WD_FD          3     /* the hub's end of the watchdog pipe */
#define WD_LINE_MAX    128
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
    int missing_pending;          /* reported missing while too young to kill */
};

static struct child children[MAX_CHILDREN];
static size_t nchildren;
static pid_t self_pid;
static sigset_t run_mask;         /* mask to restore in children */

static struct rt_log sup_log;
static int log_broken;

static struct timespec sup_started;  /* CLOCK_MONOTONIC */
static unsigned long total_exits, total_restarts;

/* Watchdog state for the current hub process. */
static long long wd_timeout_ms = WATCHDOG_S * 1000LL, wd_grace_ms = GRACE_S * 1000LL;
static int wd_read = -1;          /* read end of the pipe, -1 if none */
static int wd_heard;              /* a line has arrived from this hub */
static struct timespec wd_last;   /* when the last line (or the start) was */
static char wd_buf[WD_LINE_MAX];
static size_t wd_len;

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

static int is_hub(const struct child *c)
{
    return strcmp(c->name, "hub") == 0;
}

/* Close the watchdog pipe (the hub exited, was killed, or closed it). */
static void close_wd(void)
{
    if (wd_read != -1 && close(wd_read) == -1)
        fprintf(stderr, "supervisor: cannot close watchdog pipe: %s\n", strerror(errno));
    wd_read = -1;
    wd_len = 0;
    /* Reports from the hub that is going away no longer hold. */
    for (size_t i = 0; i < nchildren; i++)
        children[i].missing_pending = 0;
}

/*
 * Runs in the forked child: set up and exec. Never returns. wd is the write
 * end of the watchdog pipe for the hub, else -1.
 */
static void exec_child(const struct child *c, int wd)
{
    if (sigprocmask(SIG_SETMASK, &run_mask, NULL) == -1)
        _exit(126);
    /* Stop when the supervisor dies; if it already has, do not start. */
    if (prctl(PR_SET_PDEATHSIG, SIGTERM) == -1 || getppid() != self_pid)
        _exit(126);
    if (wd == -1) {
        if (unsetenv("RT_WATCHDOG_FD") == -1)
            _exit(126);
    } else {
        /* dup2 clears close-on-exec; if wd is already WD_FD, clear it here. */
        if (wd == WD_FD ? fcntl(wd, F_SETFD, 0) == -1 : dup2(wd, WD_FD) == -1)
            _exit(126);
        if (setenv("RT_WATCHDOG_FD", "3", 1) == -1)
            _exit(126);
    }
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
    int wd[2] = { -1, -1 };
    pid_t pid;

    /* The hub gets a fresh watchdog pipe. Without one it runs unwatched. */
    if (is_hub(c)) {
        close_wd();
        /* pipe2() is not POSIX; single-threaded, so nothing forks between. */
        if (pipe(wd) == -1) {
            fprintf(stderr, "supervisor: cannot make watchdog pipe: %s\n", strerror(errno));
            log_event("\"event\":\"watchdog_off\",\"errno\":%d", errno);
            wd[0] = wd[1] = -1;
        } else if (fcntl(wd[0], F_SETFD, FD_CLOEXEC) == -1 ||
                   fcntl(wd[1], F_SETFD, FD_CLOEXEC) == -1) {
            fprintf(stderr, "supervisor: cannot set up watchdog pipe: %s\n", strerror(errno));
            log_event("\"event\":\"watchdog_off\",\"errno\":%d", errno);
            for (int i = 0; i < 2; i++)
                if (close(wd[i]) == -1)
                    fprintf(stderr, "supervisor: cannot close watchdog pipe: %s\n",
                            strerror(errno));
            wd[0] = wd[1] = -1;
        }
    }
    if (fflush(stdout) == EOF) /* so the child does not inherit buffered output */
        fprintf(stderr, "supervisor: cannot flush stdout: %s\n", strerror(errno));
    pid = fork();
    if (pid == -1) {
        int err = errno;

        fprintf(stderr, "supervisor: cannot start %s: fork: %s\n", c->name, strerror(err));
        log_event("\"event\":\"start_failed\",\"child\":\"%s\",\"errno\":%d", c->name, err);
        for (int i = 0; i < 2; i++)
            if (wd[i] != -1 && close(wd[i]) == -1)
                fprintf(stderr, "supervisor: cannot close watchdog pipe: %s\n", strerror(errno));
        schedule_restart(c, now);
        return;
    }
    if (pid == 0)
        exec_child(c, wd[1]);
    if (wd[1] != -1) {
        if (close(wd[1]) == -1)
            fprintf(stderr, "supervisor: cannot close watchdog pipe: %s\n", strerror(errno));
        if (fcntl(wd[0], F_SETFL, O_NONBLOCK) == -1) {
            fprintf(stderr, "supervisor: cannot set up watchdog pipe: %s\n", strerror(errno));
            if (close(wd[0]) == -1)
                fprintf(stderr, "supervisor: cannot close watchdog pipe: %s\n", strerror(errno));
            log_event("\"event\":\"watchdog_off\",\"errno\":%d", errno);
        } else {
            wd_read = wd[0];
            wd_heard = 0;
            wd_last = *now;
            wd_len = 0;
        }
    }
    c->pid = pid;
    c->started = *now;
    c->missing_pending = 0; /* a report about an earlier process */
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
        if (is_hub(c))
            close_wd();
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

/* SIGKILL child c for the watchdog, and log why. */
static void watchdog_kill(struct child *c, const char *reason, long long quiet_ms)
{
    printf("supervisor: watchdog: killing %s (pid %ld): %s\n", c->name, (long)c->pid, reason);
    log_event("\"event\":\"watchdog_kill\",\"child\":\"%s\",\"pid\":%ld,\"reason\":\"%s\","
              "\"quiet_ms\":%lld", c->name, (long)c->pid, reason, quiet_ms);
    if (kill(c->pid, SIGKILL) == -1 && errno != ESRCH)
        fprintf(stderr, "supervisor: cannot kill %s: %s\n", c->name, strerror(errno));
}

static struct child *find_named(const char *name)
{
    for (size_t i = 0; i < nchildren; i++)
        if (strcmp(children[i].name, name) == 0)
            return &children[i];
    return NULL;
}

/* Act on one line from the hub. */
static void watchdog_line(const char *line, const struct timespec *now)
{
    struct child *c;

    wd_heard = 1;
    wd_last = *now;
    if (strcmp(line, "alive") == 0)
        return;
    if (strncmp(line, "back ", 5) == 0) {
        printf("supervisor: watchdog: hub reports %s back\n", line + 5);
        c = find_named(line + 5);
        if (c != NULL)
            c->missing_pending = 0;
        return;
    }
    if (strncmp(line, "missing ", 8) != 0) {
        fprintf(stderr, "supervisor: watchdog: unknown line from hub: %s\n", line);
        return;
    }
    c = find_named(line + 8);
    if (c == NULL || is_hub(c)) {
        printf("supervisor: watchdog: hub reports %s missing, but no such child\n", line + 8);
        return;
    }
    if (c->pid == 0) {
        printf("supervisor: watchdog: %s missing, already restarting\n", c->name);
        return;
    }
    if (elapsed_ms(&c->started, now) < RT_HEARTBEAT_TIMEOUT_MS) {
        printf("supervisor: watchdog: %s missing, but up only %lld ms; killing at %d ms "
               "unless it is reported back\n", c->name, elapsed_ms(&c->started, now),
               RT_HEARTBEAT_TIMEOUT_MS);
        c->missing_pending = 1;
        return;
    }
    watchdog_kill(c, "missing", RT_HEARTBEAT_TIMEOUT_MS);
}

/* Read what the hub has written; act on each complete line. */
static void read_watchdog(const struct timespec *now)
{
    while (wd_read != -1) {
        ssize_t n = read(wd_read, wd_buf + wd_len, sizeof wd_buf - wd_len);
        char *nl;

        if (n == -1) {
            if (errno == EINTR)
                continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                fprintf(stderr, "supervisor: watchdog read: %s\n", strerror(errno));
                close_wd();
            }
            return;
        }
        if (n == 0) { /* the hub closed its end: it is exiting */
            close_wd();
            return;
        }
        wd_len += (size_t)n;
        while ((nl = memchr(wd_buf, '\n', wd_len)) != NULL) {
            size_t used = (size_t)(nl - wd_buf) + 1;

            *nl = '\0';
            watchdog_line(wd_buf, now);
            memmove(wd_buf, wd_buf + used, wd_len - used);
            wd_len -= used;
        }
        if (wd_len == sizeof wd_buf) {
            fprintf(stderr, "supervisor: watchdog: line too long from hub; dropped\n");
            wd_len = 0;
        }
    }
}

/* Kill each child reported missing while young, once it is old enough. */
static void check_pending(const struct timespec *now)
{
    for (size_t i = 0; i < nchildren; i++) {
        struct child *c = &children[i];

        if (!c->missing_pending)
            continue;
        if (c->pid == 0) { /* exited since the report */
            c->missing_pending = 0;
            continue;
        }
        if (elapsed_ms(&c->started, now) >= RT_HEARTBEAT_TIMEOUT_MS) {
            c->missing_pending = 0;
            watchdog_kill(c, "missing", elapsed_ms(&c->started, now));
        }
    }
}

/* Kill the hub if it has been silent past the timeout (or startup grace). */
static void check_watchdog(const struct timespec *now)
{
    struct child *hub = find_named("hub");
    long long quiet, limit;

    if (wd_read == -1 || hub == NULL || hub->pid == 0)
        return;
    quiet = elapsed_ms(&wd_last, now);
    limit = wd_heard ? wd_timeout_ms : wd_grace_ms;
    if (quiet < limit)
        return;
    watchdog_kill(hub, wd_heard ? "silent" : "no report since start", quiet);
    close_wd();
}

/*
 * Sleep until a signal arrives, the watchdog pipe (if watch) is readable,
 * or timeout_ms passes, with signals unblocked. 1 if the pipe is readable,
 * 0 if not, -1 on error.
 */
static int wait_for_event(long long timeout_ms, int watch)
{
    struct timespec ts = { .tv_sec = (time_t)(timeout_ms / 1000),
                           .tv_nsec = (long)(timeout_ms % 1000) * 1000000L };
    fd_set rd;
    int fd = watch ? wd_read : -1, n;

    FD_ZERO(&rd);
    if (fd != -1)
        FD_SET(fd, &rd);
    n = pselect(fd + 1, fd != -1 ? &rd : NULL, NULL, NULL, &ts, &run_mask);
    if (n == -1) {
        if (errno == EINTR)
            return 0;
        fprintf(stderr, "supervisor: pselect: %s\n", strerror(errno));
        return -1;
    }
    return n > 0 && fd != -1 && FD_ISSET(fd, &rd);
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
        if (!child_exited && wait_for_event(left, 0) == -1)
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

    /* Options: -i (heartbeat), -w (watchdog timeout), -g (startup grace). */
    while (argc >= 2 && argv[1][0] == '-' && argv[1][1] != '\0' && argv[1][2] == '\0' &&
           strchr("iwg", argv[1][1]) != NULL) {
        char opt = argv[1][1], *end;
        long v;

        errno = 0;
        v = argc >= 3 ? strtol(argv[2], &end, 10) : 0;
        if (argc < 3 || errno != 0 || end == argv[2] || *end != '\0' || v < 1 ||
            v > HEARTBEAT_MAX_S) {
            fprintf(stderr, "supervisor: -%c wants seconds from 1 to %d\n", opt,
                    HEARTBEAT_MAX_S);
            return 1;
        }
        if (opt == 'i')
            interval_ms = v * 1000LL;
        else if (opt == 'w')
            wd_timeout_ms = v * 1000LL;
        else
            wd_grace_ms = v * 1000LL;
        argv += 2;
        argc -= 2;
    }
    if (argc < 3 || argc - 2 > MAX_CHILDREN) {
        fprintf(stderr,
                "usage: %s [-i seconds] [-w seconds] [-g seconds] <log_path> "
                "<name>=<command> ... (1-%d children)\n", prog, MAX_CHILDREN);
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
    if (rt_log_open(&sup_log, argv[1], RT_LOG_MAX_BYTES_DEFAULT, RT_LOG_KEEP_DEFAULT, &rec) == -1)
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
        check_watchdog(&now);
        check_pending(&now);
        if (!child_exited && !stop_requested) {
            int r = wait_for_event(timeout, 1);

            if (r == -1) {
                status = 2;
                break;
            }
            if (r == 1) {
                if (now_mono(&now) == -1) {
                    status = 2;
                    break;
                }
                read_watchdog(&now);
            }
        }
    }

    if (stop_children() == -1)
        status = 2;
    close_wd();
    if (rt_log_close(&sup_log) == -1 || log_broken)
        status = 2;
    if (fflush(stdout) == EOF)
        status = 2;
    return status;
}
