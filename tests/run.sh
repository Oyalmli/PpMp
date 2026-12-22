#!/bin/sh
# Runs every case in tests/*.test through the interpreter and, unless
# PPMP_TEST_BUILD=0, through a compiled program too. Both must give the same
# output, error message and exit code.
#
#   sh tests/run.sh [name-pattern]
#
# A .test file holds cases like this:
#
#   ### name [arguments for the program, such as --seed 42]
#   the program
#   --- in
#   its standard input
#   --- out
#   the standard output it must give
#   --- err
#   the standard error it must give
#   --- exit 1
#   --- trace
#   the trace `ppmp run --trace` must give (interpreter only)
#   --- warn
#   the memory warnings `ppmp build` must give
#   --- explain
#   what `ppmp build --explain-memory` must give
#   --- norun
#
# Every section is optional. A missing `out`, `err` or `warn` means nothing
# may be written there, and `--- anyerr` accepts any message. `--- norun`
# checks the warnings only, for a program that would not stop. Each line of a section
# ends in a newline unless the last one ends with \c. The program is saved as
# t.ppmp, which is the name error messages show.

root=$(cd "$(dirname "$0")/.." && pwd)
ppmp=${PPMP:-$root/ppmp}
work=$(mktemp -d "${TMPDIR:-/tmp}/ppmp-test.XXXXXX")
trap 'rm -rf "$work"' EXIT
pattern=${1:-}
build=${PPMP_TEST_BUILD:-1}

# Split the .test files into one directory per case.
awk -v out="$work" '
function emit(last,   line) {
    if (!have) return
    line = pending
    if (last && line ~ /\\c$/) printf "%s", substr(line, 1, length(line) - 2) > file
    else printf "%s\n", line > file
    have = 0
}
function section(name) {
    emit(1)
    if (file) close(file)
    file = dir "/" name
    printf "" > file
}
# Lines before the first case of a file are comments about the file.
FNR == 1 { emit(1); if (file) close(file); file = "" }
/^### / {
    emit(1)
    if (file) close(file)
    n++
    dir = sprintf("%s/%04d-%s", out, n, $2)
    system("mkdir -p \"" dir "\"")
    args = $0
    sub(/^### +[^ ]+ */, "", args)
    print args > (dir "/args")
    close(dir "/args")
    file = dir "/t.ppmp"
    printf "" > file
    next
}
/^--- exit / { emit(1); print $3 > (dir "/code"); close(dir "/code"); next }
/^--- anyerr$/ { emit(1); print "" > (dir "/anyerr"); close(dir "/anyerr"); next }
/^--- norun$/ { emit(1); print "" > (dir "/norun"); close(dir "/norun"); next }
/^--- (in|out|err|trace|warn|explain)$/ { section($2); next }
file == "" { next }
{ emit(0); pending = $0; have = 1 }
END { emit(1) }
' "$root"/tests/*.test

pass=0
fail=0

# Stops a program that runs for more than 20 seconds, where perl is there to
# do it. Such a program fails its case with exit code 142.
limit=
command -v perl > /dev/null 2>&1 && limit="perl -e alarm(20);exec(@ARGV)"

# check KIND DIR: compares the files got.out, got.err and got.code in DIR
# with what the case expects.
check() {
    kind=$1 dir=$2 ok=1
    [ -f "$dir/out" ] || : > "$dir/out"
    [ -f "$dir/err" ] || : > "$dir/err"
    want_code=0
    [ -f "$dir/code" ] && want_code=$(cat "$dir/code")
    cmp -s "$dir/out" "$dir/got.out" || ok=0
    if [ -f "$dir/anyerr" ]; then
        [ -s "$dir/got.err" ] || ok=0
    else
        cmp -s "$dir/err" "$dir/got.err" || ok=0
    fi
    [ "$(cat "$dir/got.code")" = "$want_code" ] || ok=0
    if [ $ok = 1 ]; then
        pass=$((pass + 1))
        return
    fi
    fail=$((fail + 1))
    echo "FAIL ${dir##*/} ($kind)"
    cmp -s "$dir/out" "$dir/got.out" || {
        echo "  stdout, expected then actual:"
        sed 's/^/    | /' "$dir/out"; echo
        sed 's/^/    | /' "$dir/got.out"; echo
    }
    [ -f "$dir/anyerr" ] || cmp -s "$dir/err" "$dir/got.err" || {
        echo "  stderr, expected then actual:"
        sed 's/^/    | /' "$dir/err"; echo
        sed 's/^/    | /' "$dir/got.err"; echo
    }
    [ "$(cat "$dir/got.code")" = "$want_code" ] ||
        echo "  exit code: expected $want_code, got $(cat "$dir/got.code")"
}

# analysis KIND FILE DIR: compares what the memory analysis wrote with what
# the case expects.
analysis() {
    if cmp -s "$3/$1" "$3/$2"; then
        pass=$((pass + 1))
        return
    fi
    fail=$((fail + 1))
    echo "FAIL ${3##*/} ($1)"
    echo "  expected then actual:"
    sed 's/^/    | /' "$3/$1"; echo
    sed 's/^/    | /' "$3/$2"; echo
}

for dir in "$work"/*/; do
    dir=${dir%/}
    case ${dir##*/} in *"$pattern"*) ;; *) continue ;; esac
    [ -f "$dir/in" ] || : > "$dir/in"
    args=$(cat "$dir/args")

    # Memory analysis. PPMP_CC=true stands in for the C compiler, so that
    # only the analysis runs. A program with a compile error has none.
    [ -f "$dir/warn" ] || : > "$dir/warn"
    (cd "$dir" && PPMP_CC=true "$ppmp" build t.ppmp -o t.none 2> got.warn
     echo $? > got.code)
    if [ "$(cat "$dir/got.code")" = 0 ]; then
        analysis warn got.warn "$dir"
        if [ -f "$dir/explain" ]; then
            (cd "$dir" && PPMP_CC=true "$ppmp" build t.ppmp -o t.none \
                --explain-memory 2> got.explain)
            analysis explain got.explain "$dir"
        fi
    fi
    [ -f "$dir/norun" ] && continue

    # Interpreter.
    trace=
    [ -f "$dir/trace" ] && trace="--trace got.trace"
    # shellcheck disable=SC2086
    (cd "$dir" && $limit "$ppmp" run t.ppmp $args $trace < in > got.out 2> got.err
     echo $? > got.code)
    check run "$dir"
    if [ -f "$dir/trace" ] && ! cmp -s "$dir/trace" "$dir/got.trace"; then
        fail=$((fail + 1))
        echo "FAIL ${dir##*/} (trace)"
        diff "$dir/trace" "$dir/got.trace" | sed 's/^/    /'
    fi

    # Compiled program.
    [ "$build" = 1 ] || continue
    (cd "$dir" && "$ppmp" build t.ppmp -o t.bin --no-memory-warnings > got.out 2> got.err
     echo $? > got.code)
    if [ "$(cat "$dir/got.code")" = 0 ]; then
        if [ -s "$dir/got.err" ]; then
            fail=$((fail + 1))
            echo "FAIL ${dir##*/} (build wrote to stderr)"
            sed 's/^/    | /' "$dir/got.err"
            continue
        fi
        # shellcheck disable=SC2086
        (cd "$dir" && $limit ./t.bin $args < in > got.out 2> got.err
         echo $? > got.code)
    fi
    check build "$dir"
done

echo "$pass passed, $fail failed"
[ $fail = 0 ]
