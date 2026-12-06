# 縱橫 Zongheng

網路程式設計期末專題第 12 組：即時外交策略遊戲，4–8 人、一局 15 分鐘。

設計依據是組內的《縱橫｜內部設計文件》；實作層的約定與 11/19 前的計畫在 [docs/implementation-plan.md](docs/implementation-plan.md)。

## Build

Needs a C11 compiler and make (Linux or macOS). ncurses will be needed once the client lands.

```sh
make          # build/libzh.a + tests
make test     # run unit tests (AddressSanitizer + UBSan on by default)
make itest    # server + 2/4/8 bot clients play short lockstep matches over TCP, plus disconnect cases,
              # and every match is replayed from its log to the same fingerprint (~5 min)
make SAN=     # build without sanitizers
```

## Layout

| Path | What |
|---|---|
| `common/frame.*` | message framing: 1-byte type + 2-byte length; reassembles partial reads (5.1) |
| `common/proto.*` | message type ids (5.9) and tick-command encoding (5.3) |
| `common/engine.*` | rules engine R1–R7, pure and deterministic; the contract between network and rules |
| `common/map.*` | grid maps and adjacency; maps live in `maps/` |
| `common/params.*` | parameter table, converted from seconds to ticks |
| `common/rng.*` | shared-seed PRNG (splitmix64) |
| `tests/` | unit tests; every conflict scenario in design doc 5.13 should end up here |

| `server/server.c` | lobby → meshing → running → ended; heartbeats, fingerprint check, command log thread, bots via fork+exec |
| `client/client.c` | network thread (select) + tick thread; peer mesh (lower id dials higher), lockstep |
| `tools/replay.c` | replay a command log through the engine, in the ncurses interface or headless (5.12) |
| `tests/itest.sh` | integration test: server fills every seat with bots, all must end on the same fingerprint |

### Try it by hand

Needs ncursesw (`sudo apt install libncurses-dev` on Debian/Ubuntu; macOS: `brew install ncurses`).

```sh
make
build/zh-server -n 4          # then type `start` to fill empty seats with bots
build/zh-client --name alice  # in another terminal (80x24 or larger, UTF-8)
```

Keys: arrows or `hjkl` move the cursor; `Enter` on your own stack selects it, `Enter` on an
adjacent cell sends it (type `1`-`9` first to send only that many); `Esc` cancels; `f` fires in a
standoff; `q` quits. The bottom bar is the network status: tick, who we are waiting for, direct
peer links, server, and the fingerprint check.

Alliances and secret lines (R4, R6.4):

| Key | What |
|---|---|
| `p` then a letter | let that player join you (press again to take it back) |
| `a` | join the strongest other side in the cursor cell; if you are not there yet, march there and you join on arrival |
| `d` | defect: leave every alliance you are in (your units stay; a standoff starts) |
| `c` then a letter | open a secret line to that player, or hang up if you are already on one with them |
| `m` | type a line message (`Tab` cycles quick phrases using the cursor cell, `Enter` sends, `Esc` cancels) |

Allies show in a cell as `A3+B2`. Line text goes straight to the other player over the peer link,
never through the server; an idle line hangs up by itself.

Intel cards (R6.6): hold a stack on a 檔 for a few seconds to draw a card (hand limit 2). The
server rolls the kind and tells only you; the side panel lists your hand.

| Key | What |
|---|---|
| `w` | 監視 the cursor cell: it and its neighbours are visible to you for a while, and the destinations of marches leaving them in that time show up in the log |
| `e` then two letters | 監聽 the line between those two players: their messages are copied to you; each of them may see "線路有雜音" |

Everyone sees that someone used a card, never which kind or on what. Card kinds, watch results
and tapped lines go through the server (the only thing it relays); the World never depends on
them, so lockstep and replay are unaffected. The server checks each use against the kinds it
dealt and each watched destination against the march's own commitment.

| `client/ui.h`, `client/ui_curses.c` | the interface seam (snapshot in, commands out) and the ncurses screen |

### Disconnects (5.7)

If a player drops mid-match (connection lost, or heartbeat silent for 3 s after a stall report),
the server asks every remaining player which of that player's tick commands they hold, merges
the answers with its own copies, and announces "offline from tick L+1" together with any commands
someone missed. Everyone feeds that tick to the engine as `went_offline`, so the remaining players
keep identical worlds: the dropped player's commands count as empty, its units stay put, and its
marches return to where they started (R7.4, R3.5). `make itest` kills, freezes and partially
drops bots mid-match and checks the survivors still agree. Not yet: backup relay for a single
broken peer link (P1).

### Rejoin (P1)

A player the server has declared offline can come back: run the client again with the **same
name** (`build/zh-client --name alice`, or the same name in the login). The server hands over the
setup, the intel cards you held and the whole command log (in frames of at most 64 KB); your
program runs it through its own engine, says it has caught up, and the server announces the tick
you are back from, about 3 s ahead so every client hears it first. From that tick the others wait
for your commands again and you command the units you left behind; they never moved while you were
gone (R7.4). The log records the comeback (`0x40|p` marker, log version 3), so `zh-replay` still
reproduces the match. Limits: the name is the only identity, a rejoin is refused in the last ~10 s,
and if a peer link cannot be opened after the return (each dial gives up after 1 s), the match
stalls just as a failed mesh does at the start. `make itest` kills a bot and brings it back (also: dropped again after returning,
frozen while catching up, hanging up before catching up, and a refused name that is still online).

### Replay (5.12)

The server writes every match to a command log (`game.zhlog` by default, `-o` to change it): seed,
parameters, map, every player's commands for every tick, and offline / back-online markers. `build/zh-replay`
feeds those inputs back through the same engine, so the match plays out exactly as it did.

```sh
build/zh-replay game.zhlog                       # watch it (80x24 or larger, UTF-8)
build/zh-replay --check game.zhlog               # headless: final fingerprint and scores
build/zh-replay --check --expect 72030d14db488d8f game.zhlog   # exit 2 if it differs
build/zh-replay --check --until 400 game.zhlog   # stop at tick 400 (bisecting a desync)
```

Watching: space pauses, `+`/`-` change speed (0.25x to 16x), `,`/`.` step one tick, `[`/`]` jump
10 seconds back or forward, `v` switches between the spectator view (no fog) and one player's view,
and Tab picks the player. The bottom bar shows the tick and the running fingerprint, so you can
compare it with what a client printed when chasing a desync.

Coming next: P1 items (backup relay, spectators).

## Extension seams

See [docs/implementation-plan.md §3.8](docs/implementation-plan.md): full-state fingerprint, `engine_cmd_valid`, `MAX_ADJ` + `edge` lines in map files, and the shapes server/client code should follow (one send exit, one command queue, UI reads a published `World` copy on the main thread, `struct Room`).

## Ground rules for engine code

Integers only (scores in 0.01-point units), no `time()`/`rand()`/`malloc`, ties broken by lowest player id (R7.3). Break one and clients silently desync. Any change to engine behaviour or the wire format bumps `PROTO_VERSION`.
