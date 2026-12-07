/*
 * rtlogcat.c - check RoomTrace logs without changing them.
 *
 * Reads log files (rtlog.c format) read-only and reports which records are
 * valid, which byte ranges are damaged, and where seq is not consecutive.
 * A record is valid by exactly the rules crash recovery uses
 * (rt_log_read_record). Unlike recovery, which stops at the first bad
 * record, this keeps going: after damage it looks for the next valid record
 * (one that starts a line), so every valid record after damage is found.
 *
 * Usage: rtlogcat [-v | -p] [-a] FILE...
 *   -v  also list every valid record (offset, seq, length)
 *   -p  print each valid record's payload on stdout; the report goes to
 *       stderr (for analysis: rtlogcat -p -a roomtrace.log | grep ...)
 *   -a  each FILE is a log's base path: check its rotated files oldest
 *       first (FILE.N ... FILE.1), then FILE
 * seq must run on by one across all files, in the order checked.
 *
 * Report lines (one per finding, then summaries):
 *   DAMAGED <file> offset=<o> bytes=<n> after_seq=<s|none> where=middle|end
 *   SEQ_BREAK <file> offset=<o> seq=<s> expected=<e>
 *   VALID <file> offset=<o> seq=<s> len=<n>                  (-v only)
 *   SUMMARY <file> valid=<n> seq=<first>-<last> damaged_regions=<k>
 *           damaged_bytes=<b> seq_breaks=<j> OK|PROBLEMS     (one line)
 *   TOTAL files=<f> valid=<n> damaged_regions=<k> damaged_bytes=<b>
 *         seq_breaks=<j> OK|PROBLEMS                          (one line)
 * "where=end" is damage that runs to the end of the file, as a power cut
 * mid-write leaves; "where=middle" is damage with valid records after it.
 *
 * Exit: 0 every file is all valid records with consecutive seq; 1 damage or
 * a seq break was found; 2 usage error or a file could not be read.
 */
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "rtlog.h"

#define NAME_MAX_LEN 4096
#define ROTATED_MAX  RT_LOG_KEEP_MAX

static int verbose, payloads;
static FILE *report; /* stdout, or stderr with -p */

/* Totals across files, and seq continuity from one file to the next. */
static struct {
    unsigned long long files, valid, regions, bytes, breaks;
    int have_seq;
    unsigned long long next_seq;
} all;

/* Seek, reporting failure. 0 or -1. */
static int seek_to(FILE *f, const char *name, off_t pos)
{
    if (fseeko(f, pos, SEEK_SET) == -1) {
        fprintf(stderr, "rtlogcat: %s: seek: %s\n", name, strerror(errno));
        return -1;
    }
    return 0;
}

/*
 * From pos (where no valid record starts), find where the next valid record
 * starts: the first position after pos that follows a newline and where
 * rt_log_read_record succeeds. Sets *next to it, or to size if there is
 * none. 0, or -1 on an error.
 */
static int resync(FILE *f, const char *name, off_t pos, off_t size, off_t *next)
{
    char payload[RT_LOG_PAYLOAD_MAX];
    unsigned long long seq;
    size_t len;
    off_t from = pos; /* look for a newline at or after here */

    for (;;) {
        off_t nl = from;
        int c;

        if (seek_to(f, name, from) == -1)
            return -1;
        while ((c = getc(f)) != EOF && c != '\n')
            nl++;
        if (c == EOF) {
            if (ferror(f)) {
                fprintf(stderr, "rtlogcat: %s: read error\n", name);
                return -1;
            }
            *next = size;
            return 0;
        }
        if (nl + 1 >= size) {
            *next = size;
            return 0;
        }
        if (seek_to(f, name, nl + 1) == -1)
            return -1;
        switch (rt_log_read_record(f, &seq, payload, &len)) {
        case 1:
            *next = nl + 1;
            return 0;
        case 0:
            from = nl + 1;
            break;
        default:
            fprintf(stderr, "rtlogcat: %s: read error\n", name);
            return -1;
        }
    }
}

/* Check one file. 0 if it was read (findings or not), -1 on an error. */
static int check_file(const char *name)
{
    char payload[RT_LOG_PAYLOAD_MAX];
    unsigned long long valid = 0, regions = 0, bytes = 0, breaks = 0, first = 0, last = 0;
    int have_last = 0, rc = 0;
    struct stat st;
    off_t pos = 0, size;
    FILE *f = fopen(name, "r"); /* read-only: never "r+", "w" or "a" */

    if (f == NULL) {
        fprintf(stderr, "rtlogcat: %s: %s\n", name, strerror(errno));
        return -1;
    }
    if (fstat(fileno(f), &st) == -1) {
        fprintf(stderr, "rtlogcat: %s: stat: %s\n", name, strerror(errno));
        rc = -1;
        goto out;
    }
    if (!S_ISREG(st.st_mode)) {
        fprintf(stderr, "rtlogcat: %s: not a regular file\n", name);
        rc = -1;
        goto out;
    }
    size = st.st_size;
    all.files++;
    while (pos < size) {
        unsigned long long seq;
        size_t len;
        int r;

        if (seek_to(f, name, pos) == -1) {
            rc = -1;
            goto out;
        }
        r = rt_log_read_record(f, &seq, payload, &len);
        if (r == -1) {
            fprintf(stderr, "rtlogcat: %s: read error at offset %lld\n", name, (long long)pos);
            rc = -1;
            goto out;
        }
        if (r == 1) {
            off_t end = ftello(f);

            if (end == -1) {
                fprintf(stderr, "rtlogcat: %s: ftello: %s\n", name, strerror(errno));
                rc = -1;
                goto out;
            }
            if (all.have_seq && seq != all.next_seq) {
                fprintf(report, "SEQ_BREAK %s offset=%lld seq=%llu expected=%llu\n", name,
                        (long long)pos, seq, all.next_seq);
                breaks++;
            }
            all.have_seq = 1;
            all.next_seq = seq + 1;
            if (!have_last)
                first = seq;
            last = seq;
            have_last = 1;
            valid++;
            if (verbose)
                fprintf(report, "VALID %s offset=%lld seq=%llu len=%zu\n", name, (long long)pos,
                        seq, len);
            if (payloads &&
                (fwrite(payload, 1, len, stdout) != len || putchar('\n') == EOF)) {
                fprintf(stderr, "rtlogcat: cannot write output\n");
                rc = -1;
                goto out;
            }
            pos = end;
        } else {
            off_t next;
            char after[24];

            if (resync(f, name, pos, size, &next) == -1) {
                rc = -1;
                goto out;
            }
            if (have_last)
                snprintf(after, sizeof after, "%llu", last);
            else
                strcpy(after, "none");
            fprintf(report, "DAMAGED %s offset=%lld bytes=%lld after_seq=%s where=%s\n", name,
                    (long long)pos, (long long)(next - pos), after,
                    next == size ? "end" : "middle");
            regions++;
            bytes += (unsigned long long)(next - pos);
            pos = next;
        }
    }
    if (have_last)
        fprintf(report, "SUMMARY %s valid=%llu seq=%llu-%llu", name, valid, first, last);
    else
        fprintf(report, "SUMMARY %s valid=0 seq=none", name);
    fprintf(report, " damaged_regions=%llu damaged_bytes=%llu seq_breaks=%llu %s\n", regions,
            bytes, breaks, regions + breaks == 0 ? "OK" : "PROBLEMS");
    all.valid += valid;
    all.regions += regions;
    all.bytes += bytes;
    all.breaks += breaks;
out:
    if (fclose(f) == EOF) {
        fprintf(stderr, "rtlogcat: %s: close: %s\n", name, strerror(errno));
        rc = -1;
    }
    return rc;
}

/* -a: check base.N ... base.1, then base. 0, or -1 on an error. */
static int check_set(const char *base)
{
    char name[NAME_MAX_LEN];
    int top = 0;

    for (int k = 1; k <= ROTATED_MAX; k++) {
        struct stat st;
        int n = snprintf(name, sizeof name, "%s.%d", base, k);

        if (n < 0 || (size_t)n >= sizeof name) {
            fprintf(stderr, "rtlogcat: %s: path too long\n", base);
            return -1;
        }
        if (stat(name, &st) == 0)
            top = k;
        else if (errno != ENOENT) {
            fprintf(stderr, "rtlogcat: %s: %s\n", name, strerror(errno));
            return -1;
        }
    }
    for (int k = top; k >= 1; k--) {
        struct stat st;

        snprintf(name, sizeof name, "%s.%d", base, k);
        if (stat(name, &st) == -1) {
            if (errno != ENOENT) {
                fprintf(stderr, "rtlogcat: %s: %s\n", name, strerror(errno));
                return -1;
            }
            /* A missing file in the middle of the set; the seq break after
             * it shows the records lost with it. */
            fprintf(report, "MISSING %s\n", name);
            continue;
        }
        if (check_file(name) == -1)
            return -1;
    }
    return check_file(base);
}

int main(int argc, char **argv)
{
    int opt, set = 0, err = 0;

    report = stdout;
    while ((opt = getopt(argc, argv, "vpa")) != -1) {
        switch (opt) {
        case 'v':
            verbose = 1;
            break;
        case 'p':
            payloads = 1;
            break;
        case 'a':
            set = 1;
            break;
        default:
            goto usage;
        }
    }
    if (optind >= argc || (verbose && payloads))
        goto usage;
    if (payloads)
        report = stderr;
    for (int i = optind; i < argc && !err; i++)
        err = (set ? check_set(argv[i]) : check_file(argv[i])) == -1;
    if (err)
        return 2;
    fprintf(report, "TOTAL files=%llu valid=%llu damaged_regions=%llu damaged_bytes=%llu "
            "seq_breaks=%llu %s\n", all.files, all.valid, all.regions, all.bytes, all.breaks,
            all.regions + all.breaks == 0 ? "OK" : "PROBLEMS");
    if (fflush(stdout) == EOF || ferror(stdout)) {
        fprintf(stderr, "rtlogcat: cannot write output\n");
        return 2;
    }
    return all.regions + all.breaks == 0 ? 0 : 1;
usage:
    fprintf(stderr, "usage: %s [-v | -p] [-a] FILE...\n", argv[0]);
    return 2;
}
