/*
 * test_log.c - unit tests for the append-only log (src/rtlog.c).
 *
 * Usage: test_log    (works in a new directory under $TMPDIR, or /tmp)
 * Exit codes: 0 all checks passed, 1 a check failed or setup failed.
 *
 * A power cut mid-write leaves some prefix of the bytes written; the
 * cut-at-every-offset test checks recovery for every possible prefix of a
 * log. The bit-flip test checks that damage anywhere is caught by the CRC
 * and format checks.
 */

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "rtlog.h"

#define FILE_MAX 8192

static int checks, failures;

#define CHECK(cond, ...)                                              \
    do {                                                              \
        checks++;                                                     \
        if (!(cond)) {                                                \
            failures++;                                               \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);      \
            fprintf(stderr, __VA_ARGS__);                             \
            fputc('\n', stderr);                                      \
        }                                                             \
    } while (0)

static char dir[256], path[300], tail[310];

static const char *const payloads[] = {
    "{\"a\":1}",
    "{\"b\":\"two words\"}",
    "line one\nline two",
    "",
    "x",
    "{\"rx\":\"2026-12-05T16:09:00.123Z\",\"msg\":{\"type\":\"reading\"}}",
};
#define NPAYLOADS (sizeof payloads / sizeof payloads[0])

/* Read a whole file into buf. Returns its length, or -1 if it is missing. */
static long read_file(const char *name, char *buf, size_t cap)
{
    FILE *f = fopen(name, "r");
    size_t n;

    if (f == NULL)
        return -1;
    n = fread(buf, 1, cap, f);
    if (ferror(f) || n == cap) {
        fprintf(stderr, "test_log: cannot read %s (or too big)\n", name);
        exit(1);
    }
    if (fclose(f) == EOF) {
        fprintf(stderr, "test_log: cannot close %s\n", name);
        exit(1);
    }
    return (long)n;
}

static void write_file(const char *name, const char *buf, size_t len)
{
    FILE *f = fopen(name, "w");

    if (f == NULL || fwrite(buf, 1, len, f) != len || fclose(f) == EOF) {
        fprintf(stderr, "test_log: cannot write %s: %s\n", name, strerror(errno));
        exit(1);
    }
}

static void remove_file(const char *name)
{
    if (unlink(name) == -1 && errno != ENOENT) {
        fprintf(stderr, "test_log: cannot remove %s: %s\n", name, strerror(errno));
        exit(1);
    }
}

/* "<path>.<n>" (rotated file n) into out. */
static void numbered(char *out, size_t cap, int n)
{
    int k = snprintf(out, cap, "%s.%d", path, n);

    if (k < 0 || (size_t)k >= cap) {
        fprintf(stderr, "test_log: path too long\n");
        exit(1);
    }
}

#define ROT_FILES 12 /* rotated files the tests may leave behind */

static void remove_logs(void)
{
    char name[320];

    remove_file(path);
    remove_file(tail);
    for (int k = 1; k <= ROT_FILES; k++) {
        numbered(name, sizeof name, k);
        remove_file(name);
        snprintf(name + strlen(name), sizeof name - strlen(name), ".tail");
        remove_file(name);
    }
}

static long file_size(const char *name)
{
    struct stat st;

    return stat(name, &st) == -1 ? -1 : (long)st.st_size;
}

/* Open, failing the whole run if that does not work. */
static void must_open(struct rt_log *log, struct rt_log_recovery *rec)
{
    if (rt_log_open(log, path, 0, 0, rec) == -1) {
        fprintf(stderr, "test_log: rt_log_open failed\n");
        exit(1);
    }
}

static void must_close(struct rt_log *log)
{
    if (rt_log_close(log) == -1) {
        fprintf(stderr, "test_log: rt_log_close failed\n");
        exit(1);
    }
}

/* Write a log of all payloads into ref; bounds[i] = where record i starts. */
static long make_reference(char *ref, long bounds[NPAYLOADS + 1])
{
    struct rt_log log;
    struct rt_log_recovery rec;

    remove_logs();
    must_open(&log, &rec);
    bounds[0] = 0;
    for (size_t i = 0; i < NPAYLOADS; i++) {
        CHECK(rt_log_append(&log, payloads[i], strlen(payloads[i])) == 0, "append %zu", i);
        bounds[i + 1] = (long)log.size;
    }
    must_close(&log);
    return read_file(path, ref, FILE_MAX);
}

static void test_crc(void)
{
    CHECK(rt_crc32(0, "123456789", 9) == 0xCBF43926u, "CRC-32 check value");
    CHECK(rt_crc32(0, "", 0) == 0, "CRC-32 of nothing");
    CHECK(rt_crc32(rt_crc32(0, "1234", 4), "56789", 5) == 0xCBF43926u, "chained CRC-32");
}

static void test_roundtrip(void)
{
    struct rt_log log;
    struct rt_log_recovery rec;
    char buf[FILE_MAX], want[128];
    uint32_t crc = rt_crc32(0, "0 7 {\"a\":1}", 11);

    remove_logs();
    must_open(&log, &rec);
    CHECK(rec.records == 0 && rec.cut_bytes == 0 && log.next_seq == 0, "new log is empty");
    for (size_t i = 0; i < NPAYLOADS; i++)
        CHECK(rt_log_append(&log, payloads[i], strlen(payloads[i])) == 0, "append %zu", i);
    CHECK(log.next_seq == NPAYLOADS && log.appended == NPAYLOADS, "counts after append");
    CHECK(rt_log_sync(&log) == 0 && log.syncs == 1 && !log.dirty, "sync");
    CHECK(rt_log_sync(&log) == 0 && log.syncs == 1, "sync with nothing new does nothing");
    must_close(&log);

    /* The first record, byte for byte. */
    snprintf(want, sizeof want, "RT1 %08" PRIx32 " 0 7 {\"a\":1}\n", crc);
    CHECK(read_file(path, buf, sizeof buf) > 0 && strncmp(buf, want, strlen(want)) == 0,
          "first record is \"%s\"", want);

    must_open(&log, &rec);
    CHECK(rec.records == NPAYLOADS && rec.cut_bytes == 0, "reopen keeps all records");
    CHECK(log.next_seq == NPAYLOADS, "reopen continues seq");
    CHECK(file_size(tail) == -1, "no .tail when nothing was cut");
    CHECK(rt_log_append(&log, "more", 4) == 0, "append after reopen");
    must_close(&log);
    must_open(&log, &rec);
    CHECK(rec.records == NPAYLOADS + 1 && rec.cut_bytes == 0, "record added after reopen");
    must_close(&log);
}

/* Every possible prefix of a log, as a power cut mid-write could leave it. */
static void test_every_cut(void)
{
    char ref[FILE_MAX], got[FILE_MAX];
    long bounds[NPAYLOADS + 1];
    long size = make_reference(ref, bounds);

    for (long cut = 0; cut <= size; cut++) {
        struct rt_log log;
        struct rt_log_recovery rec;
        size_t k = 0;

        while (k < NPAYLOADS && bounds[k + 1] <= cut)
            k++;
        remove_logs();
        write_file(path, ref, (size_t)cut);
        must_open(&log, &rec);
        CHECK(rec.records == k, "cut %ld: kept %llu records, want %zu", cut, rec.records, k);
        CHECK(rec.cut_bytes == cut - bounds[k], "cut %ld: cut %lld bytes, want %ld", cut,
              (long long)rec.cut_bytes, cut - bounds[k]);
        CHECK(file_size(path) == bounds[k], "cut %ld: file ends at record %zu", cut, k);
        if (cut > bounds[k])
            CHECK(read_file(tail, got, sizeof got) == cut - bounds[k] &&
                  memcmp(got, ref + bounds[k], (size_t)(cut - bounds[k])) == 0,
                  "cut %ld: .tail holds the cut bytes", cut);
        else
            CHECK(file_size(tail) == -1, "cut %ld: no .tail", cut);
        CHECK(rt_log_append(&log, "after", 5) == 0 && log.next_seq == k + 1,
              "cut %ld: append continues at seq %zu", cut, k);
        must_close(&log);
        must_open(&log, &rec);
        CHECK(rec.records == k + 1 && rec.cut_bytes == 0, "cut %ld: clean after append", cut);
        must_close(&log);
    }
}

/* A flipped bit anywhere ends the log at the record that holds it. */
static void test_bit_flips(void)
{
    static const unsigned char masks[] = { 0x01, 0x80 };
    char ref[FILE_MAX], bad[FILE_MAX];
    long bounds[NPAYLOADS + 1];
    long size = make_reference(ref, bounds);

    for (long i = 0; i < size; i++) {
        for (size_t m = 0; m < sizeof masks; m++) {
            struct rt_log log;
            struct rt_log_recovery rec;
            size_t r = 0;

            while (bounds[r + 1] <= i)
                r++;
            memcpy(bad, ref, (size_t)size);
            bad[i] = (char)(bad[i] ^ masks[m]);
            remove_logs();
            write_file(path, bad, (size_t)size);
            must_open(&log, &rec);
            CHECK(rec.records == r && rec.cut_bytes == size - bounds[r],
                  "flip 0x%02x at %ld: kept %llu records, want %zu", masks[m], i,
                  rec.records, r);
            must_close(&log);
        }
    }
}

/* Two records with good CRCs but seq 0 then 2: the second is cut. */
static void test_seq_order(void)
{
    struct rt_log log;
    struct rt_log_recovery rec;
    char buf[128];
    int n = snprintf(buf, sizeof buf, "RT1 %08" PRIx32 " 0 1 a\nRT1 %08" PRIx32 " 2 1 b\n",
                     rt_crc32(0, "0 1 a", 5), rt_crc32(0, "2 1 b", 5));

    remove_logs();
    write_file(path, buf, (size_t)n);
    must_open(&log, &rec);
    CHECK(rec.records == 1 && rec.cut_bytes == n / 2, "out-of-order seq is cut");
    must_close(&log);

    /* Leading zeros are not the canonical form, so not valid either. */
    n = snprintf(buf, sizeof buf, "RT1 %08" PRIx32 " 00 1 a\n", rt_crc32(0, "00 1 a", 6));
    remove_logs();
    write_file(path, buf, (size_t)n);
    must_open(&log, &rec);
    CHECK(rec.records == 0 && rec.cut_bytes == n, "leading zero in seq is cut");
    must_close(&log);
}

static void test_payload_limit(void)
{
    static char big[RT_LOG_PAYLOAD_MAX + 1];
    struct rt_log log;
    struct rt_log_recovery rec;
    off_t before;

    memset(big, 'p', sizeof big);
    remove_logs();
    must_open(&log, &rec);
    CHECK(rt_log_append(&log, "a", 1) == 0, "small append");
    before = log.size;
    CHECK(rt_log_append(&log, big, sizeof big) == -1, "oversized payload refused");
    CHECK(log.size == before && log.next_seq == 1 && log.write_errors == 1,
          "refused payload changes nothing");
    CHECK(rt_log_append(&log, big, RT_LOG_PAYLOAD_MAX) == 0, "payload at the limit accepted");
    must_close(&log);
    CHECK(file_size(path) == (long)log.size, "file size matches");
    must_open(&log, &rec);
    CHECK(rec.records == 2 && rec.cut_bytes == 0, "payload at the limit reads back");
    must_close(&log);
}

static void test_open_error(void)
{
    struct rt_log log;
    struct rt_log_recovery rec;
    char missing[400];

    snprintf(missing, sizeof missing, "%s/no/such/dir/x.log", dir);
    fprintf(stderr, "test_log: an open error is expected next:\n");
    CHECK(rt_log_open(&log, missing, 0, 0, &rec) == -1, "open in a missing directory fails");
}

/* ---- rotation ---------------------------------------------------------- */

#define ROT_MAX 4096 /* smallest allowed max_bytes */

/* A reading-sized payload numbered i. */
static size_t rot_payload(char *buf, size_t cap, unsigned long long i)
{
    int n = snprintf(buf, cap,
                     "{\"rx\":\"2026-12-05T10:00:00.000Z\",\"msg\":{\"type\":\"reading\","
                     "\"seq\":%llu,\"sensor\":\"bme280\",\"value\":21.5}}", i);

    if (n < 0 || (size_t)n >= cap)
        exit(1);
    return (size_t)n;
}

/* Open with rotation, failing the whole run if that does not work. */
static void rot_open(struct rt_log *log, struct rt_log_recovery *rec, int keep)
{
    if (rt_log_open(log, path, ROT_MAX, keep, rec) == -1) {
        fprintf(stderr, "test_log: rt_log_open (rotating) failed\n");
        exit(1);
    }
}

/* Append records first .. first+count-1 (payload i has seq i in it). */
static void rot_append(struct rt_log *log, unsigned long long first, unsigned long long count)
{
    char buf[256];

    for (unsigned long long i = first; i < first + count; i++) {
        size_t n = rot_payload(buf, sizeof buf, i);

        CHECK(log->next_seq == i, "next seq %llu before append (is %llu)", i, log->next_seq);
        CHECK(rt_log_append(log, buf, n) == 0, "append %llu", i);
    }
}

/*
 * Walk the rotated files oldest first (<path>.max_k ... <path>.1), then
 * <path>; each existing, non-empty one must be all valid records (nothing
 * cut), at most ROT_MAX bytes, with seq continuing from the file before
 * and each record's payload naming its own seq. Sets *first to the oldest
 * seq kept; returns the number of records kept (their seqs are
 * *first .. *first+n-1).
 */
static unsigned long long rot_chain(int max_k, unsigned long long *first, const char *what)
{
    unsigned long long n = 0, next = 0;
    int started = 0;

    *first = 0;
    for (int k = max_k; k >= 0; k--) {
        char name[320], buf[FILE_MAX];
        struct rt_log log;
        struct rt_log_recovery rec;
        long len, size;
        const char *p;

        if (k > 0)
            numbered(name, sizeof name, k);
        else
            snprintf(name, sizeof name, "%s", path);
        size = file_size(name);
        if (size <= 0)
            continue;
        CHECK(size <= ROT_MAX, "%s: %s is %ld bytes, over the limit", what, name, size);
        if (rt_log_open(&log, name, 0, 0, &rec) == -1) {
            fprintf(stderr, "test_log: cannot open %s\n", name);
            exit(1);
        }
        CHECK(rec.cut_bytes == 0 && rec.records > 0, "%s: %s is all valid records", what, name);
        if (!started) {
            *first = log.next_seq - rec.records;
            started = 1;
        } else {
            CHECK(log.next_seq - rec.records == next, "%s: %s starts at seq %llu, want %llu",
                  what, name, log.next_seq - rec.records, next);
        }
        next = log.next_seq;
        n += rec.records;
        must_close(&log);
        /* Payload i must be in the record with seq i. */
        len = read_file(name, buf, sizeof buf);
        buf[len < 0 ? 0 : len] = '\0';
        p = buf;
        for (unsigned long long q = next - rec.records; q < next; q++) {
            p = strstr(p, "RT1 ");
            if (p == NULL)
                break;
            {
                unsigned long long seq;
                char inner[64];

                CHECK(sscanf(p, "RT1 %*8x %llu", &seq) == 1 && seq == q, "%s: seq %llu", what, q);
                snprintf(inner, sizeof inner, "\"seq\":%llu,", q);
                CHECK(strstr(p, inner) != NULL && strstr(p, inner) < strchr(p, '\n'),
                      "%s: record %llu holds payload %llu", what, q, q);
            }
            p++;
        }
    }
    return n;
}

/* Every record survives rotation when nothing is old enough to delete. */
static void test_rotation_keeps_all(void)
{
    struct rt_log log;
    struct rt_log_recovery rec;
    unsigned long long first, n;

    remove_logs();
    rot_open(&log, &rec, ROT_FILES);
    rot_append(&log, 0, 250);
    CHECK(log.rotations >= 5 && log.rotations < ROT_FILES && log.rotate_errors == 0,
          "250 records rotate several times (%llu)", log.rotations);
    must_close(&log);
    n = rot_chain(ROT_FILES, &first, "keep all");
    CHECK(n == 250 && first == 0, "all 250 records kept across files (%llu from %llu)", n, first);

    /* Reopen: seq continues across files; one more round of rotations. */
    rot_open(&log, &rec, ROT_FILES);
    CHECK(log.next_seq == 250, "reopen continues seq after rotations (%llu)", log.next_seq);
    rot_append(&log, 250, 100);
    must_close(&log);
    n = rot_chain(ROT_FILES, &first, "keep all, reopened");
    CHECK(n == 350 && first == 0, "all 350 records kept after reopen (%llu)", n);
}

/* With keep 3, only <path> and <path>.1-.3 remain; only the oldest go. */
static void test_rotation_retention(void)
{
    struct rt_log log;
    struct rt_log_recovery rec;
    unsigned long long first, n;
    char name[320];

    remove_logs();
    rot_open(&log, &rec, 3);
    rot_append(&log, 0, 400);
    CHECK(log.rotations >= 8, "400 records rotate at least 8 times (%llu)", log.rotations);
    must_close(&log);
    numbered(name, sizeof name, 4);
    CHECK(file_size(name) == -1, "no <path>.4 with keep 3");
    for (int k = 1; k <= 3; k++) {
        numbered(name, sizeof name, k);
        CHECK(file_size(name) > 0, "<path>.%d kept", k);
    }
    n = rot_chain(ROT_FILES, &first, "keep 3");
    CHECK(first + n == 400 && first > 0, "newest records kept, oldest dropped (%llu..399)", first);
    CHECK(n > 3 * (ROT_MAX / 200), "at least 3 files' worth kept (%llu)", n);
}

/*
 * A crash at each step of a rotation. The log holds <path> (newest),
 * .1, .2, .3 (oldest) with keep 3; rotate() does, in order: delete .3,
 * rename .2 to .3, .1 to .2, <path> to .1, create an empty <path>. Rebuild
 * the state after each step by hand, then reopen: seq continues, no record
 * is lost or doubled except the oldest file deleted on purpose, and two
 * more rotations work.
 */
static void test_rotation_crash_points(void)
{
    for (int step = 0; step <= 5; step++) {
        struct rt_log log;
        struct rt_log_recovery rec;
        unsigned long long first0, n0, first, n, total;
        char a[320], b[320];

        remove_logs();
        rot_open(&log, &rec, 3);
        while (log.rotations < 3)
            rot_append(&log, log.next_seq, 1);
        rot_append(&log, log.next_seq, 5); /* a few records in <path> */
        total = log.next_seq;
        must_close(&log);
        n0 = rot_chain(3, &first0, "before crash");
        CHECK(first0 == 0 && n0 == total, "step %d: setup has every record", step);

        /* Steps done before the crash. */
        if (step >= 1) {
            numbered(a, sizeof a, 3);
            remove_file(a);
        }
        for (int k = 2; k >= 1 && step >= 4 - k; k--) { /* step 2: .2->.3, 3: .1->.2 */
            numbered(a, sizeof a, k);
            numbered(b, sizeof b, k + 1);
            if (rename(a, b) == -1)
                exit(1);
        }
        if (step >= 4) {
            numbered(b, sizeof b, 1);
            if (rename(path, b) == -1)
                exit(1);
        }
        if (step >= 5)
            write_file(path, "", 0);
        n0 = rot_chain(3, &first0, "after crash");
        CHECK(first0 + n0 == total, "step %d: crash loses no recent record", step);

        rot_open(&log, &rec, 3);
        CHECK(log.next_seq == total, "step %d: reopen continues at seq %llu (got %llu)", step,
              total, log.next_seq);
        CHECK(rec.cut_bytes == 0, "step %d: nothing cut", step);
        {
            unsigned long long r0 = log.rotations;

            while (log.rotations < r0 + 2)
                rot_append(&log, log.next_seq, 1);
        }
        total = log.next_seq;
        must_close(&log);
        n = rot_chain(3, &first, "after recovery");
        CHECK(first + n == total && first >= first0,
              "step %d: after recovery records run unbroken to %llu (from %llu, %llu kept)",
              step, total - 1, first, n);
    }
}

/* A rotation that fails before touching <path> keeps writing to <path>. */
static void test_rotation_failure(void)
{
    struct rt_log log;
    struct rt_log_recovery rec;
    char name[320], inside[340];

    remove_logs();
    numbered(name, sizeof name, 2);   /* keep 2: rotation deletes .2 first */
    snprintf(inside, sizeof inside, "%s/x", name);
    if (mkdir(name, 0700) == -1) /* a non-empty directory cannot be unlinked */
        exit(1);
    write_file(inside, "x", 1);
    rot_open(&log, &rec, 2);
    rot_append(&log, 0, 60); /* more than one file's worth */
    CHECK(log.rotations == 0 && log.rotate_errors > 0 && log.write_errors == 0,
          "blocked rotation is counted (errors %llu), records still written",
          log.rotate_errors);
    must_close(&log);
    remove_file(inside);
    if (rmdir(name) == -1)
        exit(1);
    numbered(name, sizeof name, 1);
    CHECK(file_size(name) == -1, "blocked rotation leaves <path> in place (no <path>.1)");
    CHECK(file_size(path) > ROT_MAX, "blocked rotation: <path> grew past the limit instead");
    rot_open(&log, &rec, 2);
    CHECK(rec.records == 60 && log.next_seq == 60, "blocked rotation: all 60 records in <path>");
    rot_append(&log, 60, 1); /* unblocked: rotates now */
    CHECK(log.rotations == 1, "rotation works once unblocked");
    must_close(&log);
}

static void test_rotation_args(void)
{
    struct rt_log log;
    struct rt_log_recovery rec;

    remove_logs();
    CHECK(rt_log_open(&log, path, ROT_MAX - 1, 3, &rec) == -1, "max_bytes below minimum refused");
    CHECK(rt_log_open(&log, path, ROT_MAX, 0, &rec) == -1, "keep 0 refused");
    CHECK(rt_log_open(&log, path, ROT_MAX, RT_LOG_KEEP_MAX + 1, &rec) == -1,
          "keep over maximum refused");
    CHECK(file_size(path) == -1, "refused open creates no file");
}

int main(void)
{
    const char *tmp = getenv("TMPDIR");
    int n;

    n = snprintf(dir, sizeof dir, "%s/rtlog.XXXXXX", tmp != NULL && *tmp ? tmp : "/tmp");
    if (n < 0 || (size_t)n >= sizeof dir || mkdtemp(dir) == NULL) {
        fprintf(stderr, "test_log: cannot make a scratch directory: %s\n", strerror(errno));
        return 1;
    }
    snprintf(path, sizeof path, "%s/test.log", dir);
    snprintf(tail, sizeof tail, "%s.tail", path);

    test_crc();
    test_roundtrip();
    test_every_cut();
    test_bit_flips();
    test_seq_order();
    test_payload_limit();
    test_open_error();
    test_rotation_keeps_all();
    test_rotation_retention();
    test_rotation_crash_points();
    test_rotation_failure();
    test_rotation_args();

    remove_logs();
    if (rmdir(dir) == -1) {
        fprintf(stderr, "test_log: cannot remove %s: %s\n", dir, strerror(errno));
        return 1;
    }
    printf("test_log: checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
