#!/bin/sh
# Host reproductions; reads the N1 tree, writes only to a temporary directory.
set -eu
N1=${1:-/home/user/roundie-n1}
HERE=$(cd "$(dirname "$0")" && pwd)
C=$N1/components/roundie_network
OUT=$(mktemp -d); trap 'rm -rf "$OUT"' EXIT
CC="gcc -std=gnu2x -Wall -Wextra -g -I$C/include"
echo "tree: $(git -C "$N1" log -1 --format='%h %s')"
echo "== existing suite"; $CC "$N1/tests/test_network.c" "$C/policy.c" "$C/credentials.c" "$C/command.c" -o "$OUT/t"; "$OUT/t"
echo "== ARCH-05 policy_events"; $CC "$HERE/policy_events.c" "$C/policy.c" -o "$OUT/e"; "$OUT/e"
echo "== ARCH-06 policy_deadline"; $CC "$HERE/policy_deadline.c" "$C/policy.c" -o "$OUT/d"; "$OUT/d"
$CC -I"$HERE/stubs" "$HERE/service_harness.c" "$C/idf/service.c" "$C/policy.c" "$C/credentials.c" -lpthread -o "$OUT/s"
for s in sleep_in_init slow_stop deinit_fails prepare_fails netif_retry prepare_blocked both_events late_ip ap_leave; do echo "== service_harness $s"; "$OUT/s" $s; done
