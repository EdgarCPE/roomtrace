/*
 * rtlog.h - RoomTrace append-only log (mechanism D). See rtlog.c for the
 * record format and the crash-consistency story.
 */
#ifndef RTLOG_H
#define RTLOG_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#define RT_LOG_PAYLOAD_MAX      1024 /* bytes in one record's payload */
#define RT_LOG_SYNC_INTERVAL_MS 1000 /* fsync at most this often while dirty */

/* Rotation: start a new file before one would pass max_bytes; keep `keep`
 * old files (<path>.1 newest ... <path>.<keep> oldest). Defaults: 16 MiB x
 * 30 old files, about 500 MB, about three weeks at the planned rates. */
#define RT_LOG_MAX_BYTES_DEFAULT (16L * 1024 * 1024)
#define RT_LOG_KEEP_DEFAULT      30
#define RT_LOG_MAX_BYTES_MIN     4096 /* well over one record */
#define RT_LOG_KEEP_MAX          1000

struct rt_log {
    int fd;
    const char *path;             /* caller's string; must outlive the log */
    unsigned long long next_seq;  /* seq of the next record */
    off_t size;                   /* end of the last complete record */
    off_t max_bytes;              /* rotate before passing this; 0 = never */
    int keep;                     /* old files to keep */
    int dirty;                    /* records written since the last fsync */
    unsigned long long appended, syncs, write_errors, rotations, rotate_errors;
};

struct rt_log_recovery {
    unsigned long long records;   /* complete, valid records kept in <path> */
    off_t cut_bytes;              /* bytes cut from the end, saved to <path>.tail */
};

/* CRC-32 (IEEE 802.3). Start with crc = 0; chain calls to cover more bytes. */
uint32_t rt_crc32(uint32_t crc, const void *buf, size_t len);

/*
 * Open or create the log, check every record, and cut anything after the
 * last valid record (saving it to <path>.tail first). seq continues from
 * the last record (from <path>.1 if <path> is empty, as after a crash
 * mid-rotation). max_bytes 0 turns rotation off; otherwise it must be at
 * least RT_LOG_MAX_BYTES_MIN, and keep 1..RT_LOG_KEEP_MAX. 0 on success,
 * -1 on error (reported on stderr).
 */
int rt_log_open(struct rt_log *log, const char *path, off_t max_bytes, int keep,
                struct rt_log_recovery *rec);

/*
 * Append one record, rotating first if it would pass max_bytes. 0 on
 * success. -1 if the record was not written (the file is unchanged; the
 * error is counted and reported). -2 if the log can no longer be used
 * safely (a failed write could not be undone, or a rotation failed after
 * the old file was renamed or while making it durable): the caller must
 * stop using the log. A rotation that fails before renaming the active
 * file is counted in rotate_errors and the record goes to the current file.
 */
int rt_log_append(struct rt_log *log, const char *payload, size_t len);

/*
 * Read-only: read the record at f's position with the same checks as
 * rt_log_open (format, length, CRC; any seq). 1 if valid: *seq, payload
 * (not NUL-terminated) and *len are set and f is just past the record.
 * 0 if no valid record starts there (f's position is then unspecified).
 * -1 on a read error. Used by rtlogcat, so it and recovery agree.
 */
int rt_log_read_record(FILE *f, unsigned long long *seq, char payload[RT_LOG_PAYLOAD_MAX],
                       size_t *len);

/* fsync if anything was written since the last sync. 0 or -1 (reported). */
int rt_log_sync(struct rt_log *log);

/* Sync and close. 0 or -1 (reported). */
int rt_log_close(struct rt_log *log);

#endif
