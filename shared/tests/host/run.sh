#!/bin/sh
# Builds and runs the host tests: the core against simulated Gen4s, the Batrium
# decoder, and the data protocol (golden vectors in clients/js/test/vectors.txt). Any C99 compiler:
#   CC=gcc tests/host/run.sh      (default: cc). macOS / Linux.
set -e
root=$(cd "$(dirname "$0")/../.." && pwd)
tmp=${TMPDIR:-/tmp}
flags="-std=c99 -O1 -g -Wall -Wextra -Wpedantic -Werror -Wno-unused-parameter -fsanitize=undefined,address"
${CC:-cc} $flags -I"$root/components/gen4core/include" \
    "$root/tests/host/sim_test.c" "$root"/components/gen4core/*.c -o "$tmp/gen4_sim_test"
${CC:-cc} $flags -I"$root/components/gen4proto/include" \
    "$root/tests/host/proto_test.c" "$root"/components/gen4proto/*.c -o "$tmp/gen4_proto_test"
${CC:-cc} $flags -I"$root/components/gen4core/include" -I"$root/components/batrium/include" \
    "$root/tests/host/batrium_test.c" "$root"/components/batrium/*.c -o "$tmp/gen4_batrium_test"
${CC:-cc} $flags -I"$root/components/gen4core/include" -I"$root/components/batrium/include" \
    "$root/tests/host/chgctl_test.c" "$root"/components/batrium/*.c -o "$tmp/gen4_chgctl_test" -lm
${CC:-cc} $flags -I"$root/components/gen4core/include" \
    "$root/tests/host/busload_test.c" "$root/components/gen4core/busload.c" -o "$tmp/gen4_busload_test"
${CC:-cc} $flags -I"$root/components/victron/include" \
    "$root/tests/host/victron_test.c" "$root/components/victron/victron.c" -o "$tmp/gen4_victron_test"
# each test: its last line (the count); its failures in full, and the script fails
run() {
    if "$1" > "$tmp/gen4_test.out" 2>&1; then tail -1 "$tmp/gen4_test.out"
    else grep -E "FAIL|checks" "$tmp/gen4_test.out"; echo "$1 failed"; exit 1; fi
}
run "$tmp/gen4_sim_test"
run "$tmp/gen4_busload_test"
run "$tmp/gen4_batrium_test"
run "$tmp/gen4_chgctl_test"
run "$tmp/gen4_victron_test"
cd "$root" && "$tmp/gen4_proto_test" "$@"
