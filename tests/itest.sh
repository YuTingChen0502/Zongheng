#!/bin/sh
# Integration test: the server fills every seat with bot clients (fork + exec),
# the bots mesh with each other over TCP and play a short match in lockstep
# (bots move, capture and fight, so this exercises the real rules, not just empty ticks).
# Passes only if every client ends on the same world fingerprint, and replaying the
# server's command log (tools/replay.c) reproduces that fingerprint.
#
# The disconnect cases (5.7) drop players mid-match; the rest must carry on and still agree.
set -u
fail=0

# run NAME [server args...]: start a match in the background, output in build/itest-NAME.out
run() {
    name=$1
    shift
    out="build/itest-$name.out"
    : >"$out"
    (timeout 120 build/zh-server -p 0 --autostart -o "build/itest-$name.zhlog" "$@" </dev/null >"$out" 2>&1
     echo "server exit $?" >>"$out") &
    pid=$!
}

# wait_tick NAME TICK: block until the match has been running for about TICK ticks
# (bots run --quiet, so we time it from the start announcement plus the 3 s countdown)
wait_tick() {
    i=0
    until grep -q 'match starts' "build/itest-$1.out" 2>/dev/null; do
        i=$((i + 1))
        [ $i -gt 300 ] && return 1
        sleep 0.1
    done
    sleep $((3 + $2 / 4))
}

# check NAME OFFLINE_COUNT: the match ended with AGREE, no desync, and that many offline announcements
check() {
    out="build/itest-$1.out"
    offline=$(grep -c 'offline from tick' "$out")
    if grep -q 'server exit 0' "$out" && grep -q 'fingerprints AGREE' "$out" &&
        ! grep -q 'DESYNC\|BUG' "$out" && [ "$offline" -eq "$2" ]; then
        echo "itest $1: ok ($(grep -o 'all [0-9]* online players' "$out" | head -1), $offline dropped," \
            "$(grep -o 'fingerprints AGREE ([0-9a-f]*)' "$out"))"
        # 5.12: replaying the server's command log must land on the same final fingerprint
        fp=$(grep -o 'fingerprints AGREE ([0-9a-f]*)' "$out" | grep -o '[0-9a-f]\{16\}')
        if ! build/zh-replay --check --expect "$fp" "build/itest-$1.zhlog" >"build/itest-$1.replay" 2>&1; then
            echo "itest $1: replay FAIL"
            cat "build/itest-$1.replay"
            fail=1
        fi
    else
        echo "itest $1: FAIL (expected $2 offline announcement(s), saw $offline)"
        grep -v '\] tick [0-9]*/' "$out"
        fail=1
    fi
}

for n in 2 4 8; do
    ticks=240; [ "$n" = 2 ] && ticks=80
    run "$n" -n "$n" -t "$ticks"
    wait "$pid"
    check "$n" 0
done

# 5.7: one bot is killed outright (SIGKILL, no goodbye) in the middle of the match
run kill1 -n 4 -t 160
wait_tick kill1 60 && pkill -9 -f -- '--name bot2( |$)'
wait "$pid"
check kill1 1

# 5.7: two bots die at once; the server handles the drops one after the other
run kill2 -n 6 -t 160
wait_tick kill2 60 && pkill -9 -f -- '--name bot(3|5)( |$)'
wait "$pid"
check kill2 2

# 5.7 via heartbeat: a frozen bot keeps its sockets open but goes silent. Its peers report
# the stall, the server waits out 〔斷線判定〕 and then drops it like any other.
run freeze -n 4 -t 160
wait_tick freeze 60 && pkill -STOP -f -- '--name bot1( |$)'
i=0 # the server reaps its bots on exit, so the frozen one must go once the match is over
until grep -q 'RUNNING -> ENDED' build/itest-freeze.out || [ $i -gt 900 ]; do i=$((i + 1)); sleep 0.1; done
pkill -9 -f -- '--name bot1( |$)'
wait "$pid"
check freeze 1
if ! grep -q 'stuck at tick' build/itest-freeze.out || ! grep -q 'heartbeat timeout' build/itest-freeze.out; then
    echo "itest freeze: FAIL (expected a stall report and a heartbeat timeout)"
    fail=1
fi

# 5.7 partial delivery: bot3's last tick reaches only some peers and never the server.
# The peers that have it must hand it over so everyone computes that tick the same way.
run partial -n 4 -t 160 --test-drop-bot 3:100
wait "$pid"
check partial 1
if ! grep -q 'offline from tick 103: our copies reached tick 101, 1 command tick(s) relayed' build/itest-partial.out; then
    echo "itest partial: FAIL (the missing tick was not relayed)"
    grep 'offline from tick' build/itest-partial.out
    fail=1
fi

exit $fail
