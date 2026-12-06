/*
 * rss.c - resident memory (RSS) of a process, read from /proc/<pid>/status.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rss.h"

long rt_rss_kb(pid_t pid)
{
    char path[64], buf[8192];
    const char *line;
    size_t len = 0;
    long kb;
    char *end;
    int fd, n;

    if (pid == 0)
        n = snprintf(path, sizeof path, "/proc/self/status");
    else
        n = snprintf(path, sizeof path, "/proc/%ld/status", (long)pid);
    if (n < 0 || (size_t)n >= sizeof path)
        return -1;
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd == -1) {
        if (errno != ENOENT && errno != ESRCH)
            fprintf(stderr, "rss: cannot open %s: %s\n", path, strerror(errno));
        return -1;
    }
    while (len < sizeof buf - 1) {
        ssize_t got = read(fd, buf + len, sizeof buf - 1 - len);

        if (got == -1) {
            if (errno == EINTR)
                continue;
            if (errno != ESRCH)
                fprintf(stderr, "rss: cannot read %s: %s\n", path, strerror(errno));
            len = 0;
            break;
        }
        if (got == 0)
            break;
        len += (size_t)got;
    }
    if (close(fd) == -1)
        fprintf(stderr, "rss: cannot close %s: %s\n", path, strerror(errno));
    buf[len] = '\0';

    /* "VmRSS:\t    1234 kB"; missing for zombies and kernel threads. */
    line = strstr(buf, "\nVmRSS:");
    if (line == NULL)
        return -1;
    errno = 0;
    kb = strtol(line + 7, &end, 10);
    if (errno != 0 || end == line + 7 || kb < 0 || strncmp(end, " kB", 3) != 0)
        return -1;
    return kb;
}
