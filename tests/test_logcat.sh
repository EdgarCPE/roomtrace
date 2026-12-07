#!/usr/bin/env bash
# test_logcat.sh - checks for rtlogcat, the read-only log checker, on real
# hub logs damaged in known ways.
# Usage: test_logcat.sh LOGCAT_BIN HUB_BIN FAKE_BIN
# Optional: LOGCAT_WRAP="valgrind ..." runs rtlogcat under a wrapper.
set -u
export LC_ALL=C # byte offsets and lengths

LOGCAT=$1
HUB=$2
FAKE=$3
WRAP=${LOGCAT_WRAP:-}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/rt-cat.XXXXXX") || exit 1
DATA=$TMP/data # every log checked lives here; it must never change
SOCK=$TMP/hub.sock
HUB_PID=
pass=0
fail=0

cleanup() {
    [ -n "$HUB_PID" ] && kill -9 "$HUB_PID" 2>/dev/null
    chmod -R u+w "$TMP" 2>/dev/null
    rm -rf "$TMP"
}
trap cleanup EXIT

ok() { echo "PASS: $1"; pass=$((pass + 1)); }
bad() { echo "FAIL: $1"; fail=$((fail + 1)); }

# Run rtlogcat; output in $TMP/cat.out (stdout and stderr), exit in CAT_ST.
cat_log() {
    $WRAP "$LOGCAT" "$@" >"$TMP/cat.out" 2>"$TMP/cat.err"
    CAT_ST=$?
    cat "$TMP/cat.err" >>"$TMP/cat.out"
}
has() { grep -qE "$1" "$TMP/cat.out"; }
count() { grep -cE "$1" "$TMP/cat.out"; }

# Make a real log with the hub: $1 = file, $2 = readings, $3... = extra hub args.
make_log() {
    local file=$1 n=$2
    shift 2
    rm -f "$SOCK"
    "$HUB" "$SOCK" "$file" "$@" >"$TMP/hub.out" 2>&1 &
    HUB_PID=$!
    for _ in $(seq 1 50); do
        grep -q 'hub: listening' "$TMP/hub.out" 2>/dev/null && break
        sleep 0.1
    done
    "$FAKE" "$SOCK" "$n" 2 >/dev/null
    for _ in $(seq 1 100); do
        [ "$(cat "$file"* 2>/dev/null | grep -c '"type":"reading"')" -ge "$n" ] && break
        sleep 0.1
    done
    kill -TERM "$HUB_PID"
    wait "$HUB_PID"
    HUB_PID=
}

# Byte offset where line $2 (1-based) of file $1 starts, and its length
# with the newline (hub logs have one record per line).
line_off() { awk -v n="$2" 'NR == n { print off + 0; exit } { off += length($0) + 1 }' "$1"; }
line_len() { awk -v n="$2" 'NR == n { print length($0) + 1; exit }' "$1"; }

# A fingerprint of everything in $DATA: names, inodes, sizes, modes, mtimes, contents.
fingerprint() {
    (cd "$DATA" && find . -print0 | sort -z | xargs -0 stat -c '%n %i %s %a %Y' &&
        find . -type f -print0 | sort -z | xargs -0 sha256sum)
}

mkdir -p "$DATA"
CLEAN=$DATA/clean.log
make_log "$CLEAN" 30
N=$(wc -l <"$CLEAN") # records: hub_start, 30 readings, hub_stop
if [ "$N" != 32 ]; then
    bad "setup: hub log has $N lines, want 32"
fi

# Damaged copies, made before the fingerprint so every check runs on them.
damaged() { cp "$CLEAN" "$DATA/$1"; }
flip() { # flip one byte in the payload of line $2 of $1
    local off
    off=$(( $(line_off "$1" "$2") + $(line_len "$1" "$2") - 5 ))
    printf 'Q' | dd of="$1" bs=1 seek="$off" conv=notrunc 2>/dev/null
}
for k in $(seq 1 "$N"); do
    damaged "flip$k.log"
    flip "$DATA/flip$k.log" "$k"
done
damaged torn.log
truncate -s $(( $(line_off "$CLEAN" "$N") + 40 )) "$DATA/torn.log"
{ head -n 5 "$CLEAN"; echo garbage; tail -n +6 "$CLEAN"; } >"$DATA/garbage.log"
{ head -n 9 "$CLEAN"; tail -n +11 "$CLEAN"; } >"$DATA/gap.log"
{ head -n 7 "$CLEAN"; echo; tail -n +8 "$CLEAN"; } >"$DATA/blank.log"
: >"$DATA/empty.log"
# A reading whose JSON has a newline in it (valid JSON whitespace).
NL=$DATA/newline.log
rm -f "$SOCK"
"$HUB" "$SOCK" "$NL" >"$TMP/hub.out" 2>&1 &
HUB_PID=$!
for _ in $(seq 1 50); do grep -q 'hub: listening' "$TMP/hub.out" 2>/dev/null && break; sleep 0.1; done
TS=$(date -u +%Y-%m-%dT%H:%M:%S.000Z)
"$FAKE" "$SOCK" 1 0 "{\"type\":\"reading\",\"seq\":0,\"sensor\":\"bme280\",\"timestamp\":\"$TS\",
\"measurement\":\"temperature\",\"value\":21.5,\"unit\":\"C\"}" >/dev/null
for _ in $(seq 1 50); do grep -q '"type":"reading"' "$NL" 2>/dev/null && break; sleep 0.1; done
kill -TERM "$HUB_PID"; wait "$HUB_PID"; HUB_PID=
# A rotated set: 4 KB files, keep 50.
mkdir -p "$DATA/rot"
make_log "$DATA/rot/roomtrace.log" 200 3600 4 50
ROT_FILES=$(ls "$DATA/rot" | wc -l)
mkdir -p "$DATA/rot_hole"
cp "$DATA/rot/"* "$DATA/rot_hole/"
rm "$DATA/rot_hole/roomtrace.log.2"
cp "$DATA/rot/roomtrace.log.3" "$DATA/rot_hole/"
chmod -R a-w "$DATA" # read-only files and directories: any write attempt fails
BEFORE=$(fingerprint)

# 1. A clean hub log: every record valid, seq 0..N-1, exit 0; -v lists each
#    record at its offset; -p prints exactly the payloads.
cat_log "$CLEAN"
if [ "$CAT_ST" = 0 ] &&
   has "^SUMMARY $CLEAN valid=$N seq=0-$((N - 1)) damaged_regions=0 damaged_bytes=0 seq_breaks=0 OK$" &&
   has "^TOTAL files=1 valid=$N damaged_regions=0 damaged_bytes=0 seq_breaks=0 OK$" &&
   [ "$(wc -l <"$TMP/cat.out")" = 2 ]; then
    ok "clean log: $N valid records, OK, exit 0"
else
    bad "clean log (exit=$CAT_ST): $(cat "$TMP/cat.out")"
fi
cat_log -v "$CLEAN"
want=$(awk '{ printf "VALID %s offset=%d seq=%d len=%d\n", f, off, NR - 1, $4; off += length($0) + 1 }' f="$CLEAN" "$CLEAN")
if [ "$CAT_ST" = 0 ] && [ "$(grep '^VALID' "$TMP/cat.out")" = "$want" ]; then
    ok "-v lists every record with its offset, seq and length"
else
    bad "-v listing (exit=$CAT_ST)"
fi
$WRAP "$LOGCAT" -p "$CLEAN" >"$TMP/payloads" 2>"$TMP/report"
st=$?
if [ "$st" = 0 ] && [ "$(cut -d ' ' -f 5- "$CLEAN")" = "$(cat "$TMP/payloads")" ] &&
   grep -q '^TOTAL .* OK$' "$TMP/report" && ! grep -q '^TOTAL' "$TMP/payloads"; then
    ok "-p prints exactly the payloads; the report goes to stderr"
else
    bad "-p payloads (exit=$st)"
fi

# 2. One corrupted byte in each record in turn: exactly that record is
#    reported damaged (its offset and length), every other record is still
#    valid, and seq breaks where the damaged record was (unless it was last).
problems=
for k in $(seq 1 "$N"); do
    f=$DATA/flip$k.log
    cat_log "$f"
    off=$(line_off "$CLEAN" "$k")
    len=$(line_len "$CLEAN" "$k")
    if [ "$k" = 1 ]; then after=none; else after=$((k - 2)); fi
    if [ "$k" = "$N" ]; then where=end; else where=middle; fi
    if [ "$CAT_ST" != 1 ] ||
       ! has "^DAMAGED $f offset=$off bytes=$len after_seq=$after where=$where$" ||
       [ "$(count '^DAMAGED')" != 1 ] ||
       ! has "^SUMMARY $f valid=$((N - 1)) " ||
       { [ "$k" -lt "$N" ] && [ "$k" -gt 1 ] && ! has "^SEQ_BREAK $f offset=$((off + len)) seq=$k expected=$((k - 1))$"; } ||
       [ "$(count '^SEQ_BREAK')" != "$([ "$k" -lt "$N" ] && [ "$k" -gt 1 ] && echo 1 || echo 0)" ]; then
        problems="$problems $k"
    fi
done
if [ -z "$problems" ]; then
    ok "a corrupted byte in each of the $N records: exactly that record reported, the rest valid"
else
    bad "corrupted record not reported exactly, records:$problems"
fi

# 3. A torn last record (power cut mid-write): damage at the end, the rest valid.
f=$DATA/torn.log
cat_log "$f"
if [ "$CAT_ST" = 1 ] &&
   has "^DAMAGED $f offset=$(line_off "$CLEAN" "$N") bytes=40 after_seq=$((N - 2)) where=end$" &&
   has "^SUMMARY $f valid=$((N - 1)) seq=0-$((N - 2)) damaged_regions=1 damaged_bytes=40 seq_breaks=0 PROBLEMS$"; then
    ok "torn last record: reported at the end, $((N - 1)) records valid"
else
    bad "torn record (exit=$CAT_ST): $(cat "$TMP/cat.out")"
fi

# 4. A garbage line between records: just those 8 bytes, no seq break.
f=$DATA/garbage.log
cat_log "$f"
if [ "$CAT_ST" = 1 ] &&
   has "^DAMAGED $f offset=$(line_off "$CLEAN" 6) bytes=8 after_seq=4 where=middle$" &&
   has "^SUMMARY $f valid=$N seq=0-$((N - 1)) damaged_regions=1 damaged_bytes=8 seq_breaks=0 PROBLEMS$"; then
    ok "garbage between records: 8 bytes reported, all $N records valid"
else
    bad "garbage (exit=$CAT_ST): $(cat "$TMP/cat.out")"
fi

# 4b. A single empty line between records: 1 byte, and the record right
#     after it is still found (the search starts at the damaged byte).
f=$DATA/blank.log
cat_log "$f"
if [ "$CAT_ST" = 1 ] &&
   has "^DAMAGED $f offset=$(line_off "$CLEAN" 8) bytes=1 after_seq=6 where=middle$" &&
   has "^SUMMARY $f valid=$N seq=0-$((N - 1)) damaged_regions=1 damaged_bytes=1 seq_breaks=0 PROBLEMS$"; then
    ok "empty line between records: 1 byte reported, all $N records valid"
else
    bad "empty line (exit=$CAT_ST): $(cat "$TMP/cat.out")"
fi

# 5. A whole record removed: every byte valid, but seq breaks there.
f=$DATA/gap.log
cat_log "$f"
if [ "$CAT_ST" = 1 ] && ! has '^DAMAGED' &&
   has "^SEQ_BREAK $f offset=$(line_off "$CLEAN" 10) seq=10 expected=9$" &&
   has "^SUMMARY $f valid=$((N - 1)) seq=0-$((N - 1)) damaged_regions=0 damaged_bytes=0 seq_breaks=1 PROBLEMS$"; then
    ok "missing record: seq break reported, no damage"
else
    bad "missing record (exit=$CAT_ST): $(cat "$TMP/cat.out")"
fi

# 6. A payload with a newline inside is one valid record (lengths, not
#    lines, delimit records); an empty file is valid and empty.
cat_log "$NL"
nl_st=$CAT_ST
nl_ok=0
has "^SUMMARY $NL valid=3 seq=0-2 damaged_regions=0 " && nl_ok=1
cat_log "$DATA/empty.log"
if [ "$nl_st" = 0 ] && [ "$nl_ok" = 1 ] && [ "$(wc -l <"$NL")" = 4 ] && [ "$CAT_ST" = 0 ] &&
   has "^SUMMARY $DATA/empty.log valid=0 seq=none damaged_regions=0 damaged_bytes=0 seq_breaks=0 OK$"; then
    ok "payload with a newline is one valid record (4 lines, 3 records); empty file is OK"
else
    bad "newline payload (exit=$nl_st) or empty file (exit=$CAT_ST): $(cat "$TMP/cat.out")"
fi

# 7. Agrees with crash recovery: on a copy, the hub's recovery keeps exactly
#    the records before the first damage rtlogcat reports.
mkdir -p "$TMP/rec"
problems=
for k in 2 15 $N; do
    cp "$DATA/flip$k.log" "$TMP/rec/r.log"
    chmod u+w "$TMP/rec/r.log"
    cat_log "$DATA/flip$k.log"
    first_off=$(sed -n 's/^DAMAGED .* offset=\([0-9]*\) .*/\1/p' "$TMP/cat.out" | head -n 1)
    before=$(grep -c "^VALID" < <($WRAP "$LOGCAT" -v "$DATA/flip$k.log" 2>/dev/null | awk -v o="$first_off" '/^VALID/ { split($3, a, "="); if (a[2] + 0 < o + 0) print }'))
    rm -f "$SOCK"
    "$HUB" "$SOCK" "$TMP/rec/r.log" >"$TMP/hub.out" 2>&1 &
    HUB_PID=$!
    for _ in $(seq 1 50); do grep -q 'hub: listening' "$TMP/hub.out" 2>/dev/null && break; sleep 0.1; done
    kill -TERM "$HUB_PID"; wait "$HUB_PID"; HUB_PID=
    size=$(stat -c %s "$DATA/flip$k.log")
    grep -q "hub: log recovered: cut $((size - first_off)) bytes after record $before," "$TMP/hub.out" ||
        problems="$problems $k"
done
if [ -z "$problems" ]; then
    ok "first damage found matches what crash recovery cuts"
else
    bad "rtlogcat and recovery disagree, records:$problems"
fi

# 8. -a checks a rotated set oldest first, with seq running on across files;
#    a missing file in the middle shows as MISSING and a seq break; files
#    given out of order break seq.
cat_log -a "$DATA/rot/roomtrace.log"
total=$(cat "$DATA/rot/"* | grep -c '^RT1 ')
if [ "$CAT_ST" = 0 ] && [ "$ROT_FILES" -ge 5 ] &&
   has "^TOTAL files=$ROT_FILES valid=$total damaged_regions=0 damaged_bytes=0 seq_breaks=0 OK$" &&
   [ "$(grep '^SUMMARY' "$TMP/cat.out" | head -n 1 | cut -d ' ' -f 2)" = "$DATA/rot/roomtrace.log.$((ROT_FILES - 1))" ] &&
   [ "$(grep '^SUMMARY' "$TMP/cat.out" | tail -n 1 | cut -d ' ' -f 2)" = "$DATA/rot/roomtrace.log" ]; then
    ok "-a: $ROT_FILES rotated files, $total records, seq unbroken across files"
else
    bad "-a on a rotated set (exit=$CAT_ST): $(tail -n 3 "$TMP/cat.out")"
fi
cat_log -a "$DATA/rot_hole/roomtrace.log"
if [ "$CAT_ST" = 1 ] && has "^MISSING $DATA/rot_hole/roomtrace.log.2$" &&
   [ "$(count '^SEQ_BREAK')" = 1 ] && has "^SEQ_BREAK $DATA/rot_hole/roomtrace.log.1 offset=0 " &&
   ! has '^DAMAGED'; then
    ok "-a: a missing file in the set is reported, with the seq break after it"
else
    bad "-a with a hole (exit=$CAT_ST): $(grep -v '^SUMMARY' "$TMP/cat.out")"
fi
cat_log "$DATA/rot/roomtrace.log" "$DATA/rot/roomtrace.log.1"
if [ "$CAT_ST" = 1 ] && has "^SEQ_BREAK $DATA/rot/roomtrace.log.1 offset=0 "; then
    ok "files out of order: seq break between them"
else
    bad "files out of order not flagged (exit=$CAT_ST)"
fi

# 9. Usage and read errors exit 2.
errs=
cat_log; [ "$CAT_ST" = 2 ] && has '^usage:' || errs="$errs no-args"
cat_log -v -p "$CLEAN"; [ "$CAT_ST" = 2 ] && has '^usage:' || errs="$errs -v-p"
cat_log -x "$CLEAN"; [ "$CAT_ST" = 2 ] || errs="$errs bad-option"
cat_log "$DATA/nosuch.log"; [ "$CAT_ST" = 2 ] && has 'nosuch.log: No such file' || errs="$errs missing"
cat_log "$DATA"; [ "$CAT_ST" = 2 ] && has 'not a regular file' || errs="$errs directory"
if [ -z "$errs" ]; then
    ok "usage errors and unreadable files: exit 2 with a message"
else
    bad "error handling:$errs"
fi

# 10. Nothing was changed: every file and directory checked above (all
#     read-only, so a write would also have failed) has the same names,
#     inodes, sizes, modes, mtimes and contents, and no file was added
#     (no .tail, no repair).
AFTER=$(fingerprint)
if [ "$BEFORE" = "$AFTER" ] && [ -n "$BEFORE" ]; then
    ok "read-only: $(find "$DATA" -type f | wc -l) files checked, none changed, none added"
else
    bad "rtlogcat changed something: $(diff <(echo "$BEFORE") <(echo "$AFTER") | head -5)"
fi

echo "passed=$pass failed=$fail"
[ "$fail" = 0 ]
