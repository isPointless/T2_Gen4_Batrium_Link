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
${CC:-cc} $flags -I"$root/components/gen4core/include" \
    "$root/tests/host/busload_test.c" "$root/components/gen4core/busload.c" -o "$tmp/gen4_busload_test"
${CC:-cc} $flags -I"$root/components/victron/include" \
    "$root/tests/host/victron_test.c" "$root/components/victron/victron.c" -o "$tmp/gen4_victron_test"
"$tmp/gen4_sim_test" | tail -1
"$tmp/gen4_busload_test" | tail -1
"$tmp/gen4_batrium_test" | tail -1
"$tmp/gen4_victron_test" | tail -1
cd "$root" && "$tmp/gen4_proto_test" "$@"
