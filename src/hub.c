/*
 * hub.c - RoomTrace hub: receives sensor readings over a Unix datagram socket.
 *
 * Step 2: receive and print datagrams, reject empty or oversized ones, shut
 * down cleanly on SIGTERM/SIGINT. Validation and logging come later.
 *
 * Usage: hub [socket_path]   (default RT_SOCK_PATH)
 * Exit codes: 0 clean shutdown, 1 startup failure, 2 runtime failure.
 */

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include "roomtrace_msg.h"

static volatile sig_atomic_t stop_requested;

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
    char buf[RT_MSG_MAX + 1];
    unsigned long received = 0, rejected = 0;
    int fd, status = 0;

    if (argc > 2) {
        fprintf(stderr, "usage: %s [socket_path]\n", argv[0]);
        return 1;
    }
    if (argc == 2)
        path = argv[1];
    if (setvbuf(stdout, NULL, _IOLBF, 0) != 0) {
        fprintf(stderr, "hub: cannot set line buffering\n");
        return 1;
    }
    if (install_handlers() == -1) {
        fprintf(stderr, "hub: cannot install signal handlers: %s\n", strerror(errno));
        return 1;
    }
    fd = open_socket(path);
    if (fd == -1)
        return 1;
    printf("hub: listening on %s\n", path);

    while (!stop_requested) {
        /* MSG_TRUNC: n is the datagram's real length, even if it didn't fit. */
        ssize_t n = recv(fd, buf, RT_MSG_MAX, MSG_TRUNC);

        if (n == -1) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue; /* signal or 1 s timeout: re-check stop_requested */
            fprintf(stderr, "hub: recv: %s\n", strerror(errno));
            status = 2;
            break;
        }
        if (n == 0) {
            rejected++;
            printf("hub: reject empty datagram\n");
            continue;
        }
        if (n > RT_MSG_MAX) {
            rejected++;
            printf("hub: reject oversized datagram (%zd bytes)\n", n);
            continue;
        }
        buf[n] = '\0';
        received++;
        printf("hub: recv %zd bytes: %s\n", n, buf);
    }

    if (close(fd) == -1) {
        report("cannot close socket for", path);
        status = 2;
    }
    if (unlink(path) == -1) {
        report("cannot remove socket", path);
        status = 2;
    }
    printf("hub: shutdown received=%lu rejected=%lu\n", received, rejected);
    if (fflush(stdout) == EOF)
        status = 2;
    return status;
}
