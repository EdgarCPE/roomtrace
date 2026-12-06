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

static void remove_logs(void)
{
    remove_file(path);
    remove_file(tail);
}

static long file_size(const char *name)
{
    struct stat st;

    return stat(name, &st) == -1 ? -1 : (long)st.st_size;
}

/* Open, failing the whole run if that does not work. */
static void must_open(struct rt_log *log, struct rt_log_recovery *rec)
{
    if (rt_log_open(log, path, rec) == -1) {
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
    CHECK(rt_log_open(&log, missing, &rec) == -1, "open in a missing directory fails");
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

    remove_logs();
    if (rmdir(dir) == -1) {
        fprintf(stderr, "test_log: cannot remove %s: %s\n", dir, strerror(errno));
        return 1;
    }
    printf("test_log: checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
