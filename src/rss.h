/*
 * rss.h - resident memory (RSS) of a process, for health records.
 */
#ifndef RSS_H
#define RSS_H

#include <sys/types.h>

/*
 * VmRSS of process pid (0 = this process) in kB, from /proc/<pid>/status.
 * -1 if it is not available: the process is gone, is a zombie (no VmRSS
 * line), or /proc cannot be read (that last case is reported on stderr).
 */
long rt_rss_kb(pid_t pid);

#endif
