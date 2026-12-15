#!/bin/sh
# Record the replays for the acceptance demo (docs/acceptance.md) into demo/replays/, each with a
# .txt next to it listing its highlights by tick. About 6 minutes: a full 6-player short match
# runs alongside the integration scenarios that stage each network conflict.
set -eu
cd "$(dirname "$0")/.."
make -s
out=demo/replays
mkdir -p "$out"

# a whole match (5 minutes, 6 bots, maps/short6.txt), in the background
build/zh-server -p 0 --autostart -n 6 -o "$out/match6.zhlog" </dev/null >build/demo-match6.out 2>&1 &
mpid=$!

# the conflicts (5.7, 5.8, rejoin, spectator): the integration test stages them
ITEST_ONLY="kill2 partial rejoin relay resync4 resync2 spectate" sh tests/integration/itest.sh
cp build/itest-kill2.zhlog "$out/drop-two.zhlog"         # two players killed at once (5.7)
cp build/itest-partial.zhlog "$out/drop-partial.zhlog"   # last tick reached only some peers (5.7)
cp build/itest-rejoin.zhlog "$out/rejoin.zhlog"          # killed, then back with the same name
# relay and resync leave no trace in the command log (it holds only correct inputs), so keep what
# the server said while it happened instead
for c in relay resync4 resync2; do
    grep -v '\] tick [0-9]*/' "build/itest-$c.out" >"$out/$c.server.txt"
done
cp build/itest-spectate.zhlog "$out/spectate.zhlog"      # the match a live spectator followed

wait "$mpid"
for f in "$out"/*.zhlog; do
    build/zh-replay --highlights "$f" >"${f%.zhlog}.txt"
done
ls -l "$out"
