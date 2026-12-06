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
cpid=

# ITEST_ONLY="kill1 freeze" runs only those cases (the macOS CI job runs a few; see ci.yml).
want() {
    [ -z "${ITEST_ONLY:-}" ] && return 0
    case " $ITEST_ONLY " in *" $1 "*) return 0 ;; *) return 1 ;; esac
}

# tlimit SECS CMD...: run CMD, killing it after SECS. Like timeout(1), which macOS does not have.
tlimit() {
    perl -e 'alarm shift; exec @ARGV or die "exec: $!"' "$@"
}

# run NAME [server args...]: start a match in the background, output in build/itest-NAME.out
run() {
    name=$1
    shift
    out="build/itest-$name.out"
    : >"$out"
    rm -f "build/itest-$name".pid-*
    (tlimit 120 build/zh-server -p 0 --autostart -o "build/itest-$name.zhlog" "$@" </dev/null >"$out" 2>&1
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

# wait_line NAME PATTERN: block until the server output has a line matching PATTERN (30 s at most)
wait_line() {
    i=0
    until grep -q "$2" "build/itest-$1.out" 2>/dev/null; do
        i=$((i + 1))
        [ $i -gt 300 ] && return 1
        sleep 0.1
    done
}

# port_of NAME: the port the server of that match listens on (it runs with -p 0)
port_of() {
    wait_line "$1" 'listening on port' && grep -o 'listening on port [0-9]*' "build/itest-$1.out" | grep -o '[0-9]*$'
}

# kill_bot NAME SIG BOT...: send SIG to those bots of that match: the ones the server spawned (it logs
# their pids) and any we started again by hand (comeback). Not pkill -f: it did not match on macOS.
kill_bot() {
    kname=$1
    ksig=$2
    shift 2
    for kb in "$@"; do
        for kp in $(grep -o "spawned $kb (pid [0-9]*)" "build/itest-$kname.out" | grep -o '[0-9]*)' | tr -d ')') \
            $(cat "build/itest-$kname.pid-$kb" 2>/dev/null); do
            kill -"$ksig" "$kp" 2>/dev/null
        done
    done
    return 0
}

# comeback NAME BOT: start bot BOT again by hand, as a returning player would; output in build/itest-NAME.client
comeback() {
    cport=$(port_of "$1")
    # perl itself goes in the background (not the tlimit function, which would put a subshell
    # there): it execs the client, so $! is the client's pid and kill_bot can reach it
    perl -e 'alarm shift; exec @ARGV or die "exec: $!"' 120 build/zh-client --bot --quiet \
        --server "127.0.0.1:$cport" --name "$2" </dev/null >"build/itest-$1.client" 2>&1 &
    cpid=$!
    echo "$cpid" >"build/itest-$1.pid-$2"
}

# check NAME OFFLINE_COUNT [FINISHED]: the match ended with AGREE, no desync, that many offline
# announcements and, if given, that many players reporting a result
check() {
    out="build/itest-$1.out"
    offline=$(grep -c 'offline from tick' "$out")
    finished=$(grep -o 'all [0-9]* online players' "$out" | grep -o '[0-9]*')
    if grep -q 'server exit 0' "$out" && grep -q 'fingerprints AGREE' "$out" &&
        ! cat "$out" "build/itest-$1.client" 2>/dev/null | grep -q 'DESYNC\|BUG' && [ "$offline" -eq "$2" ] &&
        [ "${3:-$finished}" = "$finished" ]; then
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
        echo "itest $1: FAIL (expected $2 offline announcement(s) and ${3:-any} finished, saw $offline and $finished)"
        grep -v '\] tick [0-9]*/' "$out"
        [ -f "build/itest-$1.client" ] && sed 's/^/client: /' "build/itest-$1.client"
        fail=1
    fi
}

for n in 2 4 8; do
    want "$n" || continue
    ticks=240; [ "$n" = 2 ] && ticks=80
    run "$n" -n "$n" -t "$ticks"
    wait "$pid"
    check "$n" 0
done

if want kill1; then
# 5.7: one bot is killed outright (SIGKILL, no goodbye) in the middle of the match
run kill1 -n 4 -t 160
wait_tick kill1 60 && kill_bot kill1 KILL bot2
wait "$pid"
check kill1 1
fi

if want kill2; then
# 5.7: two bots die at once; the server handles the drops one after the other
run kill2 -n 6 -t 160
wait_tick kill2 60 && kill_bot kill2 KILL bot3 bot5
wait "$pid"
check kill2 2
fi

if want freeze; then
# 5.7 via heartbeat: a frozen bot keeps its sockets open but goes silent. Its peers report
# the stall, the server waits out 〔斷線判定〕 and then drops it like any other.
run freeze -n 4 -t 160
wait_tick freeze 60 && kill_bot freeze STOP bot1
i=0 # the server reaps its bots on exit, so the frozen one must go once the match is over
until grep -q 'RUNNING -> ENDED' build/itest-freeze.out || [ $i -gt 900 ]; do i=$((i + 1)); sleep 0.1; done
kill_bot freeze KILL bot1
wait "$pid"
check freeze 1
if ! grep -q 'stuck at tick' build/itest-freeze.out || ! grep -q 'heartbeat timeout' build/itest-freeze.out; then
    echo "itest freeze: FAIL (expected a stall report and a heartbeat timeout)"
    fail=1
fi
fi

if want partial; then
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
fi

if want rejoin; then
# Rejoin (P1): bot2 is killed, then started again with the same name. It catches up from the
# server's command log, comes back on the announced tick and finishes the match with the rest.
run rejoin -n 4 -t 240
wait_tick rejoin 40 && kill_bot rejoin KILL bot2
wait_line rejoin 'offline from tick' && comeback rejoin bot2
wait "$pid"
wait "$cpid"
check rejoin 1 4
if ! grep -q 'rejoins from tick' build/itest-rejoin.out; then
    echo "itest rejoin: FAIL (no rejoin announcement)"
    fail=1
fi
fi

if want rejoin-again; then
# ...and dropped again a few seconds after it is back: the second drop works like the first.
run rejoin-again -n 4 -t 240
wait_tick rejoin-again 40 && kill_bot rejoin-again KILL bot2
wait_line rejoin-again 'offline from tick' && comeback rejoin-again bot2
wait_line rejoin-again 'rejoins from tick' && sleep 6 && kill_bot rejoin-again KILL bot2
wait "$pid"
wait "$cpid"
check rejoin-again 2 3
fi

if want rejoin-freeze; then
# The returning client freezes as soon as the server starts sending it the log. Before it said
# it caught up, the seat just goes back to offline; after that, it is dropped like anyone else.
run rejoin-freeze -n 4 -t 240
wait_tick rejoin-freeze 40 && kill_bot rejoin-freeze KILL bot2
wait_line rejoin-freeze 'offline from tick' && comeback rejoin-freeze bot2
wait_line rejoin-freeze 'is rejoining' && kill_bot rejoin-freeze STOP bot2
i=0
until grep -q 'RUNNING -> ENDED' build/itest-rejoin-freeze.out || [ $i -gt 900 ]; do i=$((i + 1)); sleep 0.1; done
kill_bot rejoin-freeze KILL bot2
wait "$cpid" 2>/dev/null # it was killed on purpose; no "Killed" line
wait "$pid"
if grep -q 'back to OFFLINE' build/itest-rejoin-freeze.out; then check rejoin-freeze 1 3; else check rejoin-freeze 2 3; fi
fi

if want rejoin-lost; then
# A returning client that hangs up before it has caught up: the seat quietly goes back to
# offline (nobody waits for it), and the real bot2 can still come back afterwards.
run rejoin-lost -n 4 -t 240
wait_tick rejoin-lost 40 && kill_bot rejoin-lost KILL bot2
wait_line rejoin-lost 'offline from tick' && python3 - "$(port_of rejoin-lost)" \
    "$(grep -o 'define PROTO_VERSION [0-9]*' src/net/proto.h | grep -o '[0-9]*$')" <<'EOF'
import socket, struct, sys
s = socket.create_connection(("127.0.0.1", int(sys.argv[1])))
name = b"bot2"  # MSG_JOIN: version u16 | name length u8 | name | listen port u16 (proto.c)
payload = struct.pack(">HB", int(sys.argv[2]), len(name)) + name + struct.pack(">H", 1)
s.sendall(struct.pack(">BH", 0x01, len(payload)) + payload)
s.recv(64)  # the welcome is on its way; leave without ever saying we caught up
s.close()
EOF
wait_line rejoin-lost 'back to OFFLINE' && comeback rejoin-lost bot2
wait "$pid"
wait "$cpid"
check rejoin-lost 1 4
if ! grep -q 'back to OFFLINE' build/itest-rejoin-lost.out || ! grep -q 'rejoins from tick' build/itest-rejoin-lost.out; then
    echo "itest rejoin-lost: FAIL (expected the seat back to offline, then a rejoin)"
    fail=1
fi
fi

if want tworejoin; then
# Two rejoins close together: player 2 comes back first and player 1 starts the moment player 2's
# return is announced, so player 1 learns of it only from the log. The lower id must still dial.
# (Player ids follow join order, so look the names up rather than assume bot2 is player 1.)
run tworejoin -n 4 -t 320
wait_line tworejoin 'match starts'
lo=$(grep -o 'player 1 (bot[0-9]*) meshed' build/itest-tworejoin.out | grep -o 'bot[0-9]*')
hi=$(grep -o 'player 2 (bot[0-9]*) meshed' build/itest-tworejoin.out | grep -o 'bot[0-9]*')
# Player 2 drops early, player 1 later: when player 1 is caught up, player 2 is offline in its
# world and its return lies ahead, known only from the log.
wait_tick tworejoin 20 && kill_bot tworejoin KILL $hi
wait_line tworejoin 'offline from tick' && sleep 5 && kill_bot tworejoin KILL $lo
i=0
until [ "$(grep -c 'offline from tick' build/itest-tworejoin.out)" -ge 2 ] || [ $i -gt 300 ]; do i=$((i + 1)); sleep 0.1; done
comeback tworejoin "$hi"
wait_line tworejoin "$hi) rejoins from tick"
tlimit 120 build/zh-client --bot --quiet --server "127.0.0.1:$(port_of tworejoin)" --name "$lo" </dev/null \
    >build/itest-tworejoin.client2 2>&1 &
c2=$!
wait "$pid"
wait "$cpid"
wait "$c2"
check tworejoin 2 4
if grep -q 'BUG\|DESYNC' build/itest-tworejoin.client2; then
    echo "itest tworejoin: FAIL ($lo)"
    cat build/itest-tworejoin.client2
    fail=1
fi
# The server's idea of "now" must not jump to the first return tick (3 s ahead) when it is
# announced: the second player is told to catch up to about the tick the match is at.
back_hi=$(grep -o "$hi) rejoins from tick [0-9]*" build/itest-tworejoin.out | grep -o '[0-9]*$')
catch_lo=$(grep "$lo) is rejoining" build/itest-tworejoin.out | grep -o 'catch up to tick [0-9]*' | grep -o '[0-9]*$')
if [ -z "$back_hi" ] || [ -z "$catch_lo" ] || [ "$catch_lo" -ge $((back_hi - 4)) ]; then
    echo "itest tworejoin: FAIL ($lo told to catch up to tick ${catch_lo:-?}, $hi back from ${back_hi:-?})"
    fail=1
fi
fi

if want rejoin-refused; then
# Refused mid-match joins; the match goes on: a name that is still online, a name not in the
# match, and an offline player coming back with too little of the match left (~10 s).
run rejoin-refused -n 4 -t 240
wait_tick rejoin-refused 40 && comeback rejoin-refused bot1
wait "$cpid"
comeback rejoin-refused nobody
wait "$cpid"
kill_bot rejoin-refused KILL bot3
sleep 40 # to about tick 200 of 240
comeback rejoin-refused bot3
wait "$pid"
wait "$cpid"
check rejoin-refused 1 3
for why in 'bot1: that player has not been declared offline' 'nobody: no player of that name' \
    'bot3: too close to the end'; do
    if ! grep -q "rejoin refused for $why" build/itest-rejoin-refused.out; then
        echo "itest rejoin-refused: FAIL (no refusal: $why)"
        fail=1
    fi
done
if ! grep -q '重連被拒：離結束太近了' build/itest-rejoin-refused.client; then
    echo "itest rejoin-refused: FAIL (the refused player was not told why)"
    cat build/itest-rejoin-refused.client
    fail=1
fi
fi

if want mesh; then
# 5.6 step 7: one bot never links with its peers (as if behind a firewall). When the mesh timeout
# runs out, the server takes its seat away (telling it why), a new bot sits down, and everyone
# meshes again; the match then runs as usual.
run mesh -n 4 -t 80 --test-no-mesh-bot 3
wait "$pid"
check mesh 0 4
if ! grep -q 'player [0-9] (bot3) reseated' build/itest-mesh.out || ! grep -q 'meshing again (epoch 1)' build/itest-mesh.out; then
    echo "itest mesh: FAIL (bot3 was not reseated)"
    grep -v '\] tick [0-9]*/' build/itest-mesh.out
    fail=1
fi
if ! grep -q '互連逾時' build/itest-mesh.out; then
    echo "itest mesh: FAIL (the reseated bot was not told why)"
    fail=1
fi
fi

if want relay; then
# 5.7 backup relay (P1): bot3 cuts its link to one peer for good at tick 60, but both keep talking to
# the server. Each reports the other stuck; the server sees both alive and relays their commands.
# Nobody is dropped and the match ends in agreement.
run relay -n 4 -t 160 --test-cut-bot 3:60
wait "$pid"
check relay 0 4
if [ "$(grep -c 'backup relay: player' build/itest-relay.out)" -ne 2 ]; then
    echo "itest relay: FAIL (expected the relay to start both ways)"
    grep -v '\] tick [0-9]*/' build/itest-relay.out
    fail=1
fi
fi

# 5.8 resync (P1): bot2's world goes wrong at tick 50 (its own score, off by 0.01). The next
# fingerprint check finds it; the server takes a correct world from a player in the majority and
# sends it to bot2, which recomputes and finishes in agreement. With 2 players there is no
# majority, so the server replays its command log to decide who is right.
for n in 4 2; do
    if want "resync$n"; then
        run "resync$n" -n "$n" -t 160 --test-corrupt-bot 2:50
        wait "$pid"
        out="build/itest-resync$n.out"
        fp=$(grep -o 'fingerprints AGREE ([0-9a-f]*)' "$out" | grep -o '[0-9a-f]\{16\}')
        if grep -q 'server exit 0' "$out" && [ -n "$fp" ] && grep -q 'DESYNC at tick' "$out" &&
            grep -q 'resync: sent player' "$out" && grep -q '已從 server 取得' "$out" &&
            build/zh-replay --check --expect "$fp" "build/itest-resync$n.zhlog" >"build/itest-resync$n.replay" 2>&1; then
            echo "itest resync$n: ok (desync found, world handed over, fingerprints AGREE ($fp), replay agrees)"
        else
            echo "itest resync$n: FAIL"
            grep -v '\] tick [0-9]*/' "$out"
            fail=1
        fi
        if [ "$n" = 2 ] && ! grep -q 'no majority' "$out"; then
            echo "itest resync2: FAIL (expected the server to replay its log)"
            fail=1
        fi
    fi
done

if want spectate; then
# P1 extras in one match: a spectator follows it live (zh-replay --watch) and must land on the
# players' fingerprint; the server deals secret missions and every bot agrees with the server on
# whether its own was done; bots turn their microphones on (--test-voice-bots) with stand-ins for
# sox, so voice frames travel on the secret lines.
ZH_VOICE_REC='while :; do head -c 800 /dev/zero; sleep 0.1; done' ZH_VOICE_PLAY='cat >/dev/null' \
    run spectate -n 4 -t 240 --test-voice-bots
tlimit 120 build/zh-replay --watch "127.0.0.1:$(port_of spectate)" --check >build/itest-spectate.watch 2>&1 &
wpid=$!
wait "$pid"
wait "$wpid"
check spectate 0
out=build/itest-spectate.out
fp=$(grep -o 'fingerprints AGREE ([0-9a-f]*)' "$out" | grep -o '[0-9a-f]\{16\}')
if ! grep -q "fingerprint $fp" build/itest-spectate.watch; then
    echo "itest spectate: FAIL (the spectator did not end on $fp)"
    cat build/itest-spectate.watch
    fail=1
fi
dealt=$(grep -c '^\[server\] mission [A-H]:' "$out")
done_s=$(grep -c '^\[server\] mission [A-H]:.* DONE$' "$out")
done_b=$(grep -c 'missions revealed at tick [0-9]*; mine DONE' "$out")
if [ "$dealt" -ne 4 ] || [ "$done_s" -ne "$done_b" ] || ! grep -q 'mission: .* -> ' build/itest-spectate.watch; then
    echo "itest spectate: FAIL (missions: $dealt dealt, server says $done_s done, bots say $done_b)"
    fail=1
fi
lines=$(grep -o 'lines [0-9]*' "$out" | awk '{s += $2} END {print s + 0}')
heard=$(grep -o 'voice [0-9]*/[0-9]*' "$out" | awk -F/ '{s += $2} END {print s + 0}')
if [ "$lines" -gt 0 ] && [ "$heard" -eq 0 ]; then
    echo "itest spectate: FAIL ($lines secret line(s) opened but no voice was heard)"
    fail=1
fi
echo "itest spectate: missions $done_s/$dealt done (bots agree), $lines line(s), $heard voice bytes heard"
fi

if want llm; then
# P2 LLM player: two seats are played through the LLM player's thread and helper-command pipe.
# CI has no API key, so a stand-in (fake_llm.sh) answers in the helper's line format with a legal
# move, an allow, a call and a message. Its actions go through the same command queue as a human's.
ZH_LLM_CMD="sh tests/integration/fake_llm.sh" run llm -n 4 -t 240 --llm-bots 2
wait "$pid"
check llm 0
calls=$(grep -c 'llm decision [0-9]*:' build/itest-llm.out)
acts=$(grep -o 'llm decision [0-9]*: [0-9]* action' build/itest-llm.out | awk '{s += $4} END {print s + 0}')
if [ "$calls" -lt 4 ] || [ "$acts" -eq 0 ] || grep -q 'llm decision .*FAILED' build/itest-llm.out; then
    echo "itest llm: FAIL ($calls decisions, $acts actions)"
    grep 'llm decision' build/itest-llm.out
    fail=1
fi
echo "itest llm: $calls decisions, $acts actions carried out"
fi

exit $fail
