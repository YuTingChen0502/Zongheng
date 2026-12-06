#!/bin/sh
# 8-player stress run (acceptance prep): a full short match with 8 bots on maps/std8.txt, a live
# spectator, and trouble on the way: one bot killed and brought back, one frozen for good, one
# killed outright. Passes when every remaining player ends on the same fingerprint, the spectator
# and the server's log replay to it too, and the match took about as long as it should.
#
#   sh tools/stress8.sh            # 1200 ticks (5 minutes)
#   sh tools/stress8.sh 400        # shorter
set -u
cd "$(dirname "$0")/.."
ticks=${1:-1200}
make -s || exit 1
out=build/stress8.out
log=build/stress8.zhlog
: >"$out"
start=$(date +%s)
build/zh-server -p 0 --autostart -n 8 -t "$ticks" -o "$log" </dev/null >"$out" 2>&1 &
spid=$!
i=0
until grep -q 'listening on port' "$out" || [ $i -gt 100 ]; do i=$((i + 1)); sleep 0.1; done
port=$(grep -o 'listening on port [0-9]*' "$out" | grep -o '[0-9]*$')
build/zh-replay --watch "127.0.0.1:$port" --check >build/stress8.watch 2>&1 &
wpid=$!
until grep -q 'match starts' "$out" || [ $i -gt 400 ]; do i=$((i + 1)); sleep 0.1; done
pid_of() { grep -o "spawned $1 (pid [0-9]*)" "$out" | grep -o '[0-9]*)' | tr -d ')'; }
at() { sleep $((3 + $1 / 4)); } # tick -> seconds after the start announcement (3 s countdown)

at $((ticks / 5)); kill -KILL "$(pid_of bot3)" 2>/dev/null; echo "killed bot3"
sleep 8
build/zh-client --bot --quiet --server "127.0.0.1:$port" --name bot3 </dev/null >build/stress8.bot3 2>&1 &
echo "bot3 coming back"
sleep $((ticks / 20)); kill -STOP "$(pid_of bot5)" 2>/dev/null; echo "froze bot5"
sleep $((ticks / 20)); kill -KILL "$(pid_of bot7)" 2>/dev/null; echo "killed bot7"

# the server reaps its bots when it exits, so the frozen one has to go once the match is over
until grep -q 'RUNNING -> ENDED' "$out" || ! kill -0 "$spid" 2>/dev/null; do sleep 0.2; done
took=$(($(date +%s) - start))
kill -KILL "$(pid_of bot5)" 2>/dev/null
wait "$spid"
wait "$wpid"
fp=$(grep -o 'fingerprints AGREE ([0-9a-f]*)' "$out" | grep -o '[0-9a-f]\{16\}')
ok=1
[ -n "$fp" ] || { echo "FAIL: no agreement"; grep -v '\] tick ' "$out" | tail -30; ok=0; }
grep -q 'DESYNC' "$out" && { echo "FAIL: desync"; ok=0; }
build/zh-replay --check --expect "$fp" "$log" >build/stress8.replay 2>&1 || { echo "FAIL: replay differs"; ok=0; }
grep -q "fingerprint $fp" build/stress8.watch || { echo "FAIL: the spectator differs"; ok=0; }
want=$((3 + ticks / 4))
echo "players finished: $(grep -o 'all [0-9]* online players' "$out"); offline announcements: $(grep -c 'offline from tick' "$out"); rejoined: $(grep -c 'rejoins from tick' "$out")"
echo "took ${took}s for a ${want}s match (plus setup); fingerprint ${fp:-none}"
[ "$took" -le $((want + 40)) ] || { echo "FAIL: the match ran too slow"; ok=0; }
[ $ok = 1 ] && echo "stress8: ok" || { echo "stress8: FAIL"; exit 1; }
