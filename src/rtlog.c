/*
 * rtlog.c - RoomTrace append-only log (mechanism D).
 *
 * Record format, one record per line:
 *
 *   RT1 <crc32> <seq> <len> <payload>\n
 *
 *   crc32    8 lowercase hex digits: CRC-32 of the bytes "<seq> <len> <payload>"
 *   seq      decimal, no leading zeros: 0 for the first record, then +1
 *   len      decimal, no leading zeros: payload length in bytes, at most
 *            RT_LOG_PAYLOAD_MAX. The reader uses len, not the newline, to find
 *            the end of the payload, so a payload may contain any bytes.
 *
 * Crash consistency:
 *   - Records are only ever appended (O_APPEND), each with one write() call.
 *     If a write fails part-way, the file is cut back to the last complete
 *     record, so a record never follows a partial one.
 *   - The caller fsyncs at most every RT_LOG_SYNC_INTERVAL_MS while records
 *     are unsynced, and on close. A power cut loses at most the records
 *     written since the last fsync.
 *   - A power cut mid-write can leave a partial or garbled last record. On
 *     open, every record is checked (format, length, CRC, seq order). The log
 *     ends at the first record that fails; anything after it is copied to
 *     <path>.tail (so even damage in the middle never silently deletes data),
 *     then cut off, and the cut is fsynced before new records are written.
 *   - The directory is fsynced after open (and after creating the .tail
 *     file) so a newly created file survives a power cut.
 *
 * Rotation (retention), when a record would take the file past max_bytes:
 *   1. fsync the active file, so everything in it is durable;
 *   2. delete <path>.<keep> (the oldest), rename <path>.<k> to <path>.<k+1>
 *      for k = keep-1 .. 1 (a missing one is skipped), rename <path> to
 *      <path>.1;
 *   3. create a new, empty <path>, and fsync the directory;
 *   then the record goes into the new file. Each rename is atomic, so a
 *   crash at any point leaves every record in exactly one file. seq
 *   continues across files: the first record of a file may have any seq,
 *   and if <path> is empty or missing on open (a crash after step 2),
 *   seq continues from the last valid record of <path>.1. Records are only
 *   ever removed by deleting the oldest file. Only <path> is checked on
 *   open, so startup time is bounded by max_bytes.
 */

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "rtlog.h"

#define PREFIX_MAX 48                           /* "<seq> <len> " */
#define RECORD_MAX (64 + RT_LOG_PAYLOAD_MAX + 1) /* "RT1 crc " + prefix + payload + \n */
#define PATH_BUF   4096

enum { REC_IOERR = -1, REC_BAD = 0, REC_OK = 1 };

static void report(const char *what, const char *path)
{
    fprintf(stderr, "log: %s %s: %s\n", what, path, strerror(errno));
}

uint32_t rt_crc32(uint32_t crc, const void *buf, size_t len)
{
    static uint32_t table[256];
    static int ready;
    const unsigned char *p = buf;

    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;

            for (int k = 0; k < 8; k++)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = 1;
    }
    crc = ~crc;
    while (len-- > 0)
        crc = table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

/* Write all len bytes, retrying on EINTR and short writes. 0 or -1. */
static int write_all(int fd, const char *buf, size_t len)
{
    while (len > 0) {
        ssize_t n = write(fd, buf, len);

        if (n == -1) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

/* fsync the directory that holds path, so a new entry in it is durable. */
static int sync_parent_dir(const char *path)
{
    char dir[PATH_BUF];
    const char *slash = strrchr(path, '/');
    int fd, rc = 0;

    if (slash == NULL) {
        strcpy(dir, ".");
    } else if (slash == path) {
        strcpy(dir, "/");
    } else {
        size_t n = (size_t)(slash - path);

        if (n >= sizeof dir) {
            fprintf(stderr, "log: path too long: %s\n", path);
            return -1;
        }
        memcpy(dir, path, n);
        dir[n] = '\0';
    }
    fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd == -1) {
        report("cannot open directory", dir);
        return -1;
    }
    if (fsync(fd) == -1) {
        report("cannot fsync directory", dir);
        rc = -1;
    }
    if (close(fd) == -1) {
        report("cannot close directory", dir);
        rc = -1;
    }
    return rc;
}

/* Read one byte into *c: REC_OK, REC_BAD at end of file, REC_IOERR on error. */
static int get(FILE *f, int *c)
{
    *c = getc(f);
    if (*c == EOF)
        return ferror(f) ? REC_IOERR : REC_BAD;
    return REC_OK;
}

/* Read a decimal of 1..max_digits digits, no leading zeros, then a space. */
static int get_decimal(FILE *f, int max_digits, unsigned long long *out)
{
    unsigned long long v = 0;
    int c, r, n = 0;

    for (;;) {
        if ((r = get(f, &c)) != REC_OK)
            return r;
        if (c == ' ')
            break;
        if (c < '0' || c > '9' || n == max_digits || (n == 1 && v == 0))
            return REC_BAD;
        v = v * 10 + (unsigned)(c - '0');
        n++;
    }
    if (n == 0)
        return REC_BAD;
    *out = v;
    return REC_OK;
}

/*
 * Read the record at the current position into payload. REC_OK if it is
 * complete, its CRC matches and its seq is *seq (any seq if any_seq); then
 * *seq is set to its seq and, if len_out is not NULL, *len_out to its
 * payload length. REC_BAD if not (or at end of file); REC_IOERR on a read
 * error.
 */
static int read_record(FILE *f, unsigned long long *want_seq, int any_seq,
                       char payload[RT_LOG_PAYLOAD_MAX], size_t *len_out)
{
    static const char magic[] = "RT1 ";
    char prefix[PREFIX_MAX];
    unsigned long long seq, len;
    uint32_t want_crc = 0, crc;
    int c, r, n;

    for (int i = 0; i < 4; i++) {
        if ((r = get(f, &c)) != REC_OK)
            return r;
        if (c != magic[i])
            return REC_BAD;
    }
    for (int i = 0; i < 8; i++) {
        if ((r = get(f, &c)) != REC_OK)
            return r;
        if (c >= '0' && c <= '9')
            want_crc = want_crc << 4 | (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            want_crc = want_crc << 4 | (uint32_t)(c - 'a' + 10);
        else
            return REC_BAD;
    }
    if ((r = get(f, &c)) != REC_OK)
        return r;
    if (c != ' ')
        return REC_BAD;
    if ((r = get_decimal(f, 19, &seq)) != REC_OK)
        return r;
    if ((r = get_decimal(f, 4, &len)) != REC_OK)
        return r;
    if ((!any_seq && seq != *want_seq) || len > RT_LOG_PAYLOAD_MAX)
        return REC_BAD;
    if (len > 0 && fread(payload, 1, len, f) != len)
        return ferror(f) ? REC_IOERR : REC_BAD;
    if ((r = get(f, &c)) != REC_OK)
        return r;
    if (c != '\n')
        return REC_BAD;

    /* The digits were read without leading zeros, so this matches the file. */
    n = snprintf(prefix, sizeof prefix, "%llu %llu ", seq, len);
    if (n < 0 || (size_t)n >= sizeof prefix)
        return REC_BAD;
    crc = rt_crc32(rt_crc32(0, prefix, (size_t)n), payload, len);
    if (crc != want_crc)
        return REC_BAD;
    *want_seq = seq;
    if (len_out != NULL)
        *len_out = (size_t)len;
    return REC_OK;
}

int rt_log_read_record(FILE *f, unsigned long long *seq, char payload[RT_LOG_PAYLOAD_MAX],
                       size_t *len)
{
    int r = read_record(f, seq, 1, payload, len);

    return r == REC_OK ? 1 : r == REC_BAD ? 0 : -1;
}

/* "<path>.<n>" into out. 0, or -1 if too long. */
static int numbered(char out[PATH_BUF], const char *path, int n)
{
    int k = snprintf(out, PATH_BUF, "%s.%d", path, n);

    if (k < 0 || k >= PATH_BUF) {
        fprintf(stderr, "log: path too long: %s\n", path);
        return -1;
    }
    return 0;
}

/*
 * The seq of the last valid record of file name, via *last. 1 if found, 0
 * if the file is missing or has no valid record, -1 on error (reported).
 */
static int last_seq(const char *name, unsigned long long *last)
{
    char payload[RT_LOG_PAYLOAD_MAX];
    unsigned long long seq = 0;
    int r, found = 0, any = 1;
    FILE *f = fopen(name, "r");

    if (f == NULL) {
        if (errno == ENOENT)
            return 0;
        report("cannot open", name);
        return -1;
    }
    while ((r = read_record(f, &seq, any, payload, NULL)) == REC_OK) {
        *last = seq;
        found = 1;
        any = 0;
        seq++;
    }
    if (r == REC_IOERR)
        report("cannot read", name);
    if (fclose(f) == EOF) {
        report("cannot close", name);
        r = REC_IOERR;
    }
    return r == REC_IOERR ? -1 : found;
}

/* Append bytes [from, to) of f to <path>.tail and fsync it. 0 or -1. */
static int save_tail(FILE *f, const char *path, off_t from, off_t to)
{
    char name[PATH_BUF], buf[4096];
    int fd, rc = 0, n;

    n = snprintf(name, sizeof name, "%s.tail", path);
    if (n < 0 || (size_t)n >= sizeof name) {
        fprintf(stderr, "log: path too long: %s\n", path);
        return -1;
    }
    if (fseeko(f, from, SEEK_SET) == -1) {
        report("cannot seek in", path);
        return -1;
    }
    fd = open(name, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd == -1) {
        report("cannot open", name);
        return -1;
    }
    while (from < to) {
        size_t want = (size_t)(to - from) < sizeof buf ? (size_t)(to - from) : sizeof buf;
        size_t got = fread(buf, 1, want, f);

        if (got == 0) {
            if (ferror(f))
                report("cannot read", path);
            else
                fprintf(stderr, "log: %s ended early while saving its tail\n", path);
            rc = -1;
            goto done;
        }
        if (write_all(fd, buf, got) == -1) {
            report("cannot write", name);
            rc = -1;
            goto done;
        }
        from += (off_t)got;
    }
    if (fsync(fd) == -1) {
        report("cannot fsync", name);
        rc = -1;
    }
done:
    if (close(fd) == -1) {
        report("cannot close", name);
        rc = -1;
    }
    if (rc == 0)
        rc = sync_parent_dir(name);
    return rc;
}

int rt_log_open(struct rt_log *log, const char *path, off_t max_bytes, int keep,
                struct rt_log_recovery *rec)
{
    char payload[RT_LOG_PAYLOAD_MAX], prev[PATH_BUF];
    unsigned long long seq = 0;
    off_t good = 0, end;
    FILE *f;
    int r, any = 1;

    memset(log, 0, sizeof *log);
    memset(rec, 0, sizeof *rec);
    log->fd = -1;
    if (max_bytes != 0 &&
        (max_bytes < RT_LOG_MAX_BYTES_MIN || keep < 1 || keep > RT_LOG_KEEP_MAX)) {
        fprintf(stderr, "log: %s: rotation wants max_bytes >= %d and keep 1..%d\n", path,
                RT_LOG_MAX_BYTES_MIN, RT_LOG_KEEP_MAX);
        return -1;
    }
    if (strlen(path) + 8 >= PATH_BUF) { /* room for ".<keep>" and ".tail" */
        fprintf(stderr, "log: path too long: %s\n", path);
        return -1;
    }
    log->max_bytes = max_bytes;
    log->keep = keep;
    log->path = path;
    log->fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (log->fd == -1) {
        report("cannot open", path);
        return -1;
    }
    if (sync_parent_dir(path) == -1)
        goto fail;

    f = fopen(path, "r");
    if (f == NULL) {
        report("cannot open for reading", path);
        goto fail;
    }
    while ((r = read_record(f, &seq, any, payload, NULL)) == REC_OK) {
        rec->records++;
        any = 0;
        seq++; /* the next record's seq */
        good = ftello(f);
        if (good == -1) {
            report("cannot get position in", path);
            goto fail_f;
        }
    }
    if (r == REC_IOERR) {
        report("cannot read", path);
        goto fail_f;
    }
    if (fseeko(f, 0, SEEK_END) == -1 || (end = ftello(f)) == -1) {
        report("cannot find the end of", path);
        goto fail_f;
    }
    if (end > good) {
        if (save_tail(f, path, good, end) == -1)
            goto fail_f;
        if (ftruncate(log->fd, good) == -1) {
            report("cannot cut", path);
            goto fail_f;
        }
        if (fsync(log->fd) == -1) {
            report("cannot fsync", path);
            goto fail_f;
        }
        rec->cut_bytes = end - good;
    }
    if (fclose(f) == EOF) {
        report("cannot close reader for", path);
        goto fail;
    }
    log->size = good;
    log->next_seq = seq;
    if (rec->records == 0) {
        /* Empty: new, or a crash came right after a rotation. Continue
         * from the newest old file, if there is one. */
        unsigned long long last;
        int found;

        if (numbered(prev, path, 1) == -1)
            goto fail;
        found = last_seq(prev, &last);
        if (found == -1)
            goto fail;
        if (found)
            log->next_seq = last + 1;
    }
    return 0;

fail_f:
    if (fclose(f) == EOF)
        report("cannot close reader for", path);
fail:
    if (close(log->fd) == -1)
        report("cannot close", path);
    log->fd = -1;
    return -1;
}

/*
 * Rotate (see the top of this file). 0 on success. -1 if nothing that
 * matters changed (the active file is still open and in place). -2 if the
 * log cannot be used safely any more.
 */
static int rotate(struct rt_log *log)
{
    char from[PATH_BUF], to[PATH_BUF];
    int fd;

    if (fsync(log->fd) == -1) {
        report("cannot fsync before rotating", log->path);
        return -2;
    }
    log->dirty = 0;
    log->syncs++;
    if (numbered(to, log->path, log->keep) == -1)
        return -1;
    if (unlink(to) == -1 && errno != ENOENT) {
        report("cannot delete oldest log", to);
        return -1;
    }
    for (int k = log->keep - 1; k >= 1; k--) {
        if (numbered(from, log->path, k) == -1 || numbered(to, log->path, k + 1) == -1)
            return -1;
        if (rename(from, to) == -1 && errno != ENOENT) {
            report("cannot rename old log", from);
            return -1;
        }
    }
    if (numbered(to, log->path, 1) == -1)
        return -1;
    if (rename(log->path, to) == -1) {
        report("cannot rotate", log->path);
        return -1;
    }
    /* From here the old file is <path>.1; there is no going back. */
    if (close(log->fd) == -1)
        report("cannot close rotated", to);
    log->fd = -1;
    fd = open(log->path, O_WRONLY | O_APPEND | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd == -1) {
        report("cannot create new", log->path);
        return -2;
    }
    log->fd = fd;
    log->size = 0;
    if (sync_parent_dir(log->path) == -1)
        return -2;
    log->rotations++;
    return 0;
}

int rt_log_append(struct rt_log *log, const char *payload, size_t len)
{
    char prefix[PREFIX_MAX], record[RECORD_MAX];
    uint32_t crc;
    int n, h;

    if (len > RT_LOG_PAYLOAD_MAX) {
        fprintf(stderr, "log: %s: payload of %zu bytes is over the %d-byte limit\n",
                log->path, len, RT_LOG_PAYLOAD_MAX);
        log->write_errors++;
        return -1;
    }
    n = snprintf(prefix, sizeof prefix, "%llu %zu ", log->next_seq, len);
    if (n < 0 || (size_t)n >= sizeof prefix) {
        fprintf(stderr, "log: %s: cannot format record header\n", log->path);
        log->write_errors++;
        return -1;
    }
    crc = rt_crc32(rt_crc32(0, prefix, (size_t)n), payload, len);
    h = snprintf(record, sizeof record, "RT1 %08" PRIx32 " %s", crc, prefix);
    if (h < 0 || (size_t)h + len + 1 > sizeof record) {
        fprintf(stderr, "log: %s: cannot format record\n", log->path);
        log->write_errors++;
        return -1;
    }
    memcpy(record + h, payload, len);
    record[(size_t)h + len] = '\n';

    if (log->max_bytes > 0 && log->size > 0 &&
        log->size + (off_t)((size_t)h + len + 1) > log->max_bytes) {
        int r = rotate(log);

        if (r == -2) {
            log->write_errors++;
            return -2;
        }
        if (r == -1)
            log->rotate_errors++; /* keep writing to the current file */
    }

    if (write_all(log->fd, record, (size_t)h + len + 1) == -1) {
        report("cannot append to", log->path);
        log->write_errors++;
        /* Remove any partial record so the next one starts on a boundary. */
        if (ftruncate(log->fd, log->size) == -1) {
            report("cannot remove partial record from", log->path);
            return -2;
        }
        return -1;
    }
    log->size += (off_t)((size_t)h + len + 1);
    log->next_seq++;
    log->appended++;
    log->dirty = 1;
    return 0;
}

int rt_log_sync(struct rt_log *log)
{
    if (!log->dirty)
        return 0;
    if (fsync(log->fd) == -1) {
        report("cannot fsync", log->path);
        return -1;
    }
    log->dirty = 0;
    log->syncs++;
    return 0;
}

int rt_log_close(struct rt_log *log)
{
    int rc;

    if (log->fd == -1) /* lost in a failed rotation */
        return -1;
    rc = rt_log_sync(log);
    if (close(log->fd) == -1) {
        report("cannot close", log->path);
        rc = -1;
    }
    log->fd = -1;
    return rc;
}
