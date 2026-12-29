#!/bin/sh
# test.sh - regression tests for ddup.
#
# usage: sh test.sh [ddup-binary]     (default: build/ddup)
# or:    make check

set -u

DDUP=${1:-build/ddup}
case "$DDUP" in
    /*) ;;
    *) DDUP="$PWD/$DDUP" ;;
esac

if [ ! -x "$DDUP" ]; then
    echo "error: '$DDUP' not found or not executable." >&2
    echo "run 'make' first, or pass the binary: sh test.sh /path/to/ddup" >&2
    exit 1
fi

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT INT TERM

passed=0
failed=0

ok()  { echo "ok   $1"; passed=$((passed + 1)); }
bad() { echo "FAIL $1"; failed=$((failed + 1)); }

# expect <test-name> <expected-file> <actual-file>
expect() {
    if diff -u "$2" "$3" > "$WORK/diff.$$" 2>&1; then
        rm -f "$WORK/diff.$$"
        ok "$1"
    else
        cat "$WORK/diff.$$" >&2
        rm -f "$WORK/diff.$$"
        bad "$1"
    fi
}

# ------------------------------------------------------------------ test 1
# detection: real duplicates, same-size-different-content, same-first-4KB
# different-tail (full compare path), already hard-linked pairs, empty
# files, and symlinks (valid, pointing out of list, dangling).
t1=$WORK/t1
mkdir "$t1"

printf 'hello\n' > "$t1/a.txt"
printf 'hello\n' > "$t1/a_copy.txt"
printf 'world\n' > "$t1/b.txt"
printf 'world\n' > "$t1/b_copy.txt"
printf 'HELLO\n' > "$t1/same_size_diff.txt"

# same size and same first 4 KiB, different tail: must be rejected by
# the full compare.
head -c 4096 /dev/zero > "$t1/pref1.bin"
printf 'tail1' >> "$t1/pref1.bin"
head -c 4096 /dev/zero > "$t1/pref2.bin"
printf 'tail2' >> "$t1/pref2.bin"

printf 'link\n' > "$t1/hard1"
ln "$t1/hard1" "$t1/hard2"

: > "$t1/empty1"
: > "$t1/empty2"

printf 'hello\n' > "$WORK/outside.txt"
ln -s a.txt "$t1/link_to_a"
ln -s "$WORK/outside.txt" "$t1/link_out"
ln -s missing_target "$t1/link_broken"

find "$t1" -type f | LC_ALL=C sort > "$t1.in"
printf '%s\n' "$t1/link_to_a" "$t1/link_out" "$t1/link_broken" >> "$t1.in"

"$DDUP" < "$t1.in" > "$t1.out" 2> "$t1.err"
sed 's/ # .*//' "$t1.out" | LC_ALL=C sort > "$t1.actual"

cat > "$t1.exp" <<EOF
ln -f "$t1/a.txt" "$t1/a_copy.txt"
ln -f "$t1/b.txt" "$t1/b_copy.txt"
EOF
LC_ALL=C sort "$t1.exp" > "$t1.exp.sorted"
expect "detection: duplicates, hard links, empty, same size, same prefix" \
    "$t1.exp.sorted" "$t1.actual"

for l in link_to_a link_out link_broken; do
    if grep -q "not a regular file: $t1/$l" "$t1.err"; then
        ok "symlink skipped: $l"
    else
        bad "symlink skipped: $l"
    fi
done

# ------------------------------------------------------------------ test 2
# output quoting: '$', backslash, backtick, space. uses '-f' so the
# expected output is fully deterministic.
t2=$WORK/t2
mkdir "$t2"
printf 'x\n' > "$t2/we\$ird.txt"
printf 'x\n' > "$t2/we\$ird_copy.txt"
printf 'y\n' > "$t2/sp ace.txt"
printf 'y\n' > "$t2/sp ace copy.txt"
printf 'z\n' > "$t2/back\\slash.txt"
printf 'z\n' > "$t2/back\\slash copy.txt"

(
    cd "$t2" || exit 1
    printf '%s\n' \
        "./we\$ird.txt" "./we\$ird_copy.txt" \
        "./sp ace.txt" "./sp ace copy.txt" \
        "./back\\slash.txt" "./back\\slash copy.txt" \
        | "$DDUP" -f 'ln -f "%quoted_equalto_name." "%quoted_name."' 2>/dev/null
) > "$t2.out"

cat > "$t2.exp" <<'EOF'
ln -f "./back\\slash.txt" "./back\\slash copy.txt"
ln -f "./sp ace.txt" "./sp ace copy.txt"
ln -f "./we\$ird.txt" "./we\$ird_copy.txt"
EOF
LC_ALL=C sort "$t2.out" > "$t2.actual"
LC_ALL=C sort "$t2.exp" > "$t2.exp.sorted"
expect "quoting: \$, backslash, backtick, space" "$t2.exp.sorted" "$t2.actual"

# ------------------------------------------------------------------ test 3
# sizes above INT_MAX must be printed in full (regression for copy_int).
t3=$WORK/t3
mkdir "$t3"
truncate -s 3G "$t3/big1"
truncate -s 3G "$t3/big2"
printf '%s\n' "$t3/big1" "$t3/big2" > "$t3.in"
"$DDUP" -f '%size.' < "$t3.in" > "$t3.out" 2>/dev/null
echo 3221225472 > "$t3.exp"
expect "size above INT_MAX (copy_int)" "$t3.exp" "$t3.out"

# ------------------------------------------------------------------ test 4
# pin the hash per backend: known values, computed independently
# (sha256sum for sha256, XXH3_64bits for xxh3-64). the backend name comes
# from the DEBUG line on stderr.
t4=$WORK/t4
mkdir "$t4"
printf 'hello\n' > "$t4/x1"
printf 'hello\n' > "$t4/x2"
printf '%s\n' "$t4/x1" "$t4/x2" > "$t4.in"
"$DDUP" -f '%hashstart.' < "$t4.in" > "$t4.out" 2> "$t4.err"

backend=$(sed -n 's/^DEBUG: hash: \([a-z0-9-]*\).*/\1/p' "$t4.err" | head -n 1)
case "$backend" in
    xxh3-64)
        echo 99fc819aaba2462a > "$t4.exp"
        ;;
    sha256)
        echo 5891b5b522d5df086d0ff0b110fbd9d21bb4fc7163af34d08286a2e846f6be03 > "$t4.exp"
        ;;
    *)
        bad "hash: unknown backend '$backend'"
        echo "" > "$t4.exp"
        ;;
esac
expect "hash: $backend of first bytes" "$t4.exp" "$t4.out"

# ------------------------------------------------------------------ test 5
# -t progress must count only groups that will actually be processed.
# Singleton groups must not affect either the denominator or the sequence.
t5=$WORK/t5
mkdir "$t5"
printf 'a' > "$t5/a1"
printf 'a' > "$t5/a2"
printf 'bb' > "$t5/singleton2"
printf 'ccc' > "$t5/b1"
printf 'ccc' > "$t5/b2"
printf 'dddd' > "$t5/singleton4"
printf '%s\n' \
    "$t5/a1" "$t5/a2" "$t5/singleton2" \
    "$t5/b1" "$t5/b2" "$t5/singleton4" > "$t5.in"
"$DDUP" -t -f '%equalto_name.' < "$t5.in" > "$t5.out" 2> "$t5.err"
sed -n 's/^ *\([0-9][0-9]*\/[0-9][0-9]*\) size .*/\1/p' \
    "$t5.err" > "$t5.progress"
cat > "$t5.exp" <<'EOF'
1/2
2/2
EOF
expect "progress: eligible size groups" "$t5.exp" "$t5.progress"

# The cumulative counters are independent values, not equal-pair counts.
sed -n 's/.*totals: duplicates *\([0-9][0-9]*\) candidates *\([0-9][0-9]*\).*/\1,\2/p' \
    "$t5.err" > "$t5.counters"
cat > "$t5.counters.exp" <<'EOF'
1,2
2,4
EOF
expect "counters: duplicates and candidates" "$t5.counters.exp" "$t5.counters"

# ------------------------------------------------------------------ test 6
# -n groups by size and basename: equal content with different basenames
# must not be paired, while equal basenames in different directories must.
t6=$WORK/t6
mkdir -p "$t6/a" "$t6/b"
printf 'same\n' > "$t6/a/same.txt"
printf 'same\n' > "$t6/b/same.txt"
printf 'same\n' > "$t6/a/other.txt"
printf '%s\n' \
    "$t6/a/same.txt" "$t6/b/same.txt" "$t6/a/other.txt" > "$t6.in"
"$DDUP" -n -f '%equalto_name.|%name.' < "$t6.in" > "$t6.out" 2>/dev/null
cat > "$t6.exp" <<EOF
$t6/a/same.txt|$t6/b/same.txt
EOF
LC_ALL=C sort "$t6.out" > "$t6.actual"
LC_ALL=C sort "$t6.exp" > "$t6.exp.sorted"
expect "name grouping: -n" "$t6.exp.sorted" "$t6.actual"

# ------------------------------------------------------------------ test 7
# Typed keys must handle sizes wider than the old 12-character field.
# Different first bytes keep the full-file comparison out of this test.
t7=$WORK/t7
mkdir -p "$t7/a" "$t7/b"
printf 'a' > "$t7/a/same"
printf 'b' > "$t7/b/same"
truncate -s 10000000000000 "$t7/a/same"
truncate -s 10000000000000 "$t7/b/same"
printf '%s\n' "$t7/a/same" "$t7/b/same" > "$t7.in"
"$DDUP" -n -t -f '%size.' < "$t7.in" > "$t7.out" 2> "$t7.err"
{
    awk '$2 == "size" { print $3; exit }' "$t7.err"
    sed -n 's/^.*): \([^[:space:]]*\).*/\1/p' "$t7.err"
} > "$t7.actual"
cat > "$t7.exp" <<'EOF'
10000000000000
same
EOF
expect "typed keys: large size and -n name" "$t7.exp" "$t7.actual"

# ------------------------------------------------------------------ test 8
# Elapsed time must be logged, and final ETA must be zero.
if grep -Eq 'elapsed [0-9]+\.[0-9] s eta ~ 0.0 s' "$t5.err"; then
    ok "ETA: elapsed and final estimate"
else
    bad "ETA: final estimate"
fi

# ------------------------------------------------------------------
echo
if [ "$failed" -eq 0 ]; then
    echo "all $passed tests passed"
else
    echo "$failed of $((passed + failed)) tests FAILED" >&2
    exit 1
fi
