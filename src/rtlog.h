/*
 * rtlog.h - RoomTrace append-only log (mechanism D). See rtlog.c for the
 * record format and the crash-consistency story.
 */
#ifndef RTLOG_H
#define RTLOG_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define RT_LOG_PAYLOAD_MAX      1024 /* bytes in one record's payload */
#define RT_LOG_SYNC_INTERVAL_MS 1000 /* fsync at most this often while dirty */

struct rt_log {
    int fd;
    const char *path;             /* caller's string; must outlive the log */
    unsigned long long next_seq;  /* seq of the next record */
    off_t size;                   /* end of the last complete record */
    int dirty;                    /* records written since the last fsync */
    unsigned long long appended, syncs, write_errors;
};

struct rt_log_recovery {
    unsigned long long records;   /* complete, valid records kept */
    off_t cut_bytes;              /* bytes cut from the end, saved to <path>.tail */
};

/* CRC-32 (IEEE 802.3). Start with crc = 0; chain calls to cover more bytes. */
uint32_t rt_crc32(uint32_t crc, const void *buf, size_t len);

/*
 * Open or create the log, check every record, and cut anything after the
 * last valid record (saving it to <path>.tail first). 0 on success, -1 on
 * error (reported on stderr).
 */
int rt_log_open(struct rt_log *log, const char *path, struct rt_log_recovery *rec);

/*
 * Append one record. 0 on success. -1 if the record was not written (the
 * file is unchanged; the error is counted and reported). -2 if a failed
 * write could not be undone: the caller must stop using the log.
 */
int rt_log_append(struct rt_log *log, const char *payload, size_t len);

/* fsync if anything was written since the last sync. 0 or -1 (reported). */
int rt_log_sync(struct rt_log *log);

/* Sync and close. 0 or -1 (reported). */
int rt_log_close(struct rt_log *log);

#endif
