#!/bin/sh

# Checks the riscv64 JIT on a 64-bit little-endian host, or the riscv32 JIT on
# a 32-bit one, without an emulator: the emitted code runs in the model of
# riscv64-jit-model.c.  The build directory needs the JIT; the "noct" command
# of the model is left there.
#
#   run-riscv64-jit-model.sh BUILD_DIR
#
# For riscv32 on x86, the build and this script both need
# CC='gcc -m32 -malign-double'.

set -eu

case_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$case_dir/../.." && pwd)
build_dir=${1:-build-static}
case "$build_dir" in
/*) ;;
*) build_dir="$root/$build_dir" ;;
esac

cc=${CC:-cc}
flags=$build_dir/CMakeFiles/noct.dir/flags.make
defines=$(grep '^C_DEFINES' "$flags" | tr ' ' '\n' | grep '^-DNOCT_USE_')

build_model()
{
    # shellcheck disable=SC2086
    $cc -O1 -g $defines -I"$root/include" -I"$root/include/noct" \
        -I"$root/src/core" -I"$root/src/optimizer" "$@" \
        "$build_dir/libnoctapi.a" "$build_dir/libnoct.a" -lm -lpthread -ldl -lutil
}

echo 'Constants'
build_model -DRISCV_MODEL_SELFTEST "$case_dir/riscv64-jit-model.c" \
    -o "$build_dir/riscv-model-selftest"
"$build_dir/riscv-model-selftest"

echo 'Scripts'
cli_objects=$(find "$build_dir/CMakeFiles/noctcli.dir" -name '*.o')
# shellcheck disable=SC2086
build_model $cli_objects "$case_dir/riscv64-jit-model.c" \
    -o "$build_dir/noct-riscv-model"
for options in '-j' '-j -O2'; do
    count=0
    for tc in "$case_dir"/00-syntax/*.noct; do
        name=$(basename -- "$tc")
        (cd "$case_dir/00-syntax" &&
            # shellcheck disable=SC2086
            timeout 60 "$build_dir/noct-riscv-model" $options "$name") \
            > "$build_dir/riscv-model.out" || true
        diff "$tc.out" "$build_dir/riscv-model.out"
        count=$((count + 1))
    done
    echo "($options) $count scripts passed."
done
echo 'All tests passed.'
