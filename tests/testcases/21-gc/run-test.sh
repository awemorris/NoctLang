#!/bin/sh

set -eu

suite_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$suite_dir/../../.." && pwd)
build_dir=${1:-"$root/build-static"}
case "$build_dir" in
/*) ;;
*) build_dir="$root/$build_dir" ;;
esac
NOCT=${NOCT:-"$build_dir/noct"}

# The outputs stay here for a look at a failure; the next run overwrites them.
work="$build_dir/test-tmp/21-gc"
mkdir -p "$work"

# A mistake in the collector can turn a program into an endless loop.
limit=
if command -v timeout >/dev/null 2>&1; then
    limit='timeout 60'
fi

# A single-threaded build has no Thread API.
threads=1
if [ -f "$build_dir/CMakeCache.txt" ]; then
    for option in NOCT_ENABLE_MULTITHREAD NOCT_ENABLE_API_THREAD; do
        if ! grep -q "^$option:BOOL=ON\$" "$build_dir/CMakeCache.txt"; then
            threads=0
        fi
    done
fi

# The finalizer case opens files.
files=1
if [ -f "$build_dir/CMakeCache.txt" ] &&
   ! grep -q '^NOCT_ENABLE_API_FILE:BOOL=ON$' "$build_dir/CMakeCache.txt"; then
    files=0
fi

# A small heap moves the objects through all of the spaces early, fills the
# graduate space, and sends middle-sized containers straight to tenure.
small_heap='--gc-nursery-size=65536 --gc-graduate-size=8192'
small_heap="$small_heap --gc-lop-threshold=4096 --gc-tenure-size=16777216"

cd "$suite_dir"

# Runs one program with both heaps against its golden output.  The first
# argument names the run, and the second one the log and the outputs.
run_case()
{
    run=$1
    name=$2
    program=$3
    expected=$4
    shift 4
    for heap in default small; do
        heap_options=
        if [ "$heap" = small ]; then
            heap_options=$small_heap
        fi
        out="$work/$name-$run-$heap"
        echo "$name ($heap heap)"
        # shellcheck disable=SC2086
        if ! $limit "$NOCT" "$@" $heap_options "$program" \
                > "$out.out" 2> "$out.err"; then
            echo "$name failed; the end of $out.err:" >&2
            tail -n 5 "$out.err" >&2
            return 1
        fi
        diff "$expected" "$out.out"
    done
}

# Runs every case with the given options.
run_cases()
{
    run=$1
    label=$2
    shift 2
    echo "($label)"
    for tc in *.noct; do
        # The finalizer case needs a limit of open files; see below.
        if [ "$tc" = 07-finalizer.noct ]; then
            continue
        fi
        run_case "$run" "${tc%.noct}" "$tc" "$tc.out" "$@"
    done
    for seed in 1 2 3 4; do
        run_case "$run" "05-graph-$seed" "$work/05-graph-$seed.noct" \
            "05-graph-$seed.out" "$@"
    done
}

# Makes the random programs.
for seed in 1 2 3 4; do
    sed "s/SEED/$seed/;s/STEPS/6000/;s/BIG/300/g;s/GCF/40/" \
        05-graph.noct.in > "$work/05-graph-$seed.noct"
done

echo 'NoctLang GC Tests'
echo

# The three runs are independent, so they run at once; their logs are
# printed afterwards in the usual order.
(set -e; run_cases 1 'Interpreter' -j0) > "$work/log-1" 2>&1 &
pid1=$!
(set -e; run_cases 2 'JIT' -j) > "$work/log-2" 2>&1 &
pid2=$!
(set -e; run_cases 3 'JIT + -O2' -j -O2) > "$work/log-3" 2>&1 &
pid3=$!
status=0
wait "$pid1" || status=1
wait "$pid2" || status=1
wait "$pid3" || status=1
cat "$work/log-1" "$work/log-2" "$work/log-3"
if [ "$status" -ne 0 ]; then
    exit 1
fi

# The cases with four threads fill the processors, so their runs take turns.
run_threads()
{
    name=$1
    steps=$2
    sed "s/STEPS/$steps/" "$name.noct.in" > "$work/$name.noct"
    run_case 1 "$name" "$work/$name.noct" "$name.noct.out" -j0
    run_case 2 "$name" "$work/$name.noct" "$name.noct.out" -j
    run_case 3 "$name" "$work/$name.noct" "$name.noct.out" -j -O2
}
if [ "$threads" -eq 1 ]; then
    echo '(Threads: interpreter, JIT, JIT + -O2)'
    run_threads 06-threads 3000
    run_threads 10-threads-resize 20000
    run_threads 11-threads-copy 2000
fi

# A handle that is not finalized keeps its file open.  The limit holds only
# for this subshell.
if [ "$files" -eq 1 ]; then
    echo '(Finalizers: interpreter, JIT, JIT + -O2)'
    (
        set -e
        ulimit -n 40
        run_case 1 07-finalizer 07-finalizer.noct 07-finalizer.noct.out -j0
        run_case 2 07-finalizer 07-finalizer.noct 07-finalizer.noct.out -j
        run_case 3 07-finalizer 07-finalizer.noct 07-finalizer.noct.out -j -O2
    )
fi
echo 'All GC tests passed.'
