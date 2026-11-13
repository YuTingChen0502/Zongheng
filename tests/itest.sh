#!/bin/sh
# Integration test: the server fills every seat with bot clients (fork + exec),
# the bots mesh with each other over TCP and play a short match in lockstep
# (bots move, capture and fight, so this exercises the real rules, not just empty ticks).
# Passes only if every client ends on the same world fingerprint.
set -u
fail=0
for n in 2 4 8; do
    ticks=240; [ "$n" = 2 ] && ticks=80
    log="build/itest-$n.zhlog"
    out="build/itest-$n.out"
    if timeout 120 build/zh-server -p 0 -n "$n" -t "$ticks" --autostart -o "$log" </dev/null >"$out" 2>&1; then
        echo "itest $n players: ok ($(grep -o 'fingerprints AGREE ([0-9a-f]*)' "$out"))"
    else
        echo "itest $n players: FAIL"
        cat "$out"
        fail=1
    fi
done
exit $fail
