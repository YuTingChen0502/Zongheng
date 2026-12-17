# 縱橫 Zongheng

網路程式設計期末專題第 12 組：即時外交策略遊戲，4–8 人；驗收用 5 分鐘縮短版（`zh-server --standard` 是 15 分鐘標準版）。

- 設計依據（規則、架構、決策、改動紀錄）：[docs/design.md](docs/design.md)。架構是 P2P lockstep：玩家之間 mesh 傳指令和密線，server 負責配對、對帳、斷線仲裁、指令紀錄、情報卡與重連。
- 實作層的約定（資料結構、指令編碼、擴充接縫）：[docs/implementation-plan.md](docs/implementation-plan.md)。

## Build

Needs a C11 compiler and make (Linux or macOS), and ncurses for the terminal client. The graphical
client needs raylib as well (see below).

```sh
make          # build/libzh.a, server, clients, tests, and the raylib GUI if raylib is installed
make test     # run unit tests (AddressSanitizer + UBSan on by default)
make itest    # server + 2/4/8 bot clients play short lockstep matches over TCP, plus disconnect cases,
              # rejoin cases, and every match is replayed from its log to the same fingerprint (~13 min)
make SAN=     # build without sanitizers
build/zh-sim -n 6 -g 2000   # balance simulator: bots play 2000 matches through the engine (docs/balance.md)
make gui      # build/zh-gui and build/zh-replay-gui (raylib; `make` builds them too when raylib is found)
```

## Layout

```
src/
  core/      rules engine and its pure helpers: no sockets, no clock, no threads
             engine (R1-R7), map, params (seconds -> ticks), rng (splitmix64), sha256, cmdlog,
             bot_brain (bot decisions), worldio (resync)
  net/       frame (1-byte type + 2-byte length, reassembles partial reads), proto (5.3, 5.9), net (sockets), buf
  server/    zh-server: main (connection thread, 5.10 dispatch), lobby, drop (5.7), rejoin, intel,
             log_writer (log thread), timer (timer thread), spectate (spectators); shared server.h
  client/    zh-client / zh-gui: main, net_thread, tick_thread, bot, llm (P2), intel, rejoin, resync, extras (voice),
             ui_bridge; shared client.h
  ui/        ui.h (the interface seam), playback (replay core), curses/ (terminal), gui/ (raylib)
tools/       replay.c (zh-replay, also the spectator), sim.c (zh-sim), llm_call.sh (LLM player), gen_glyphs.sh
tests/
  unit/      one test_*.c per module; the 5.13 conflict scenarios live here
  integration/itest.sh   real server + bots over TCP: drops, rejoins, every log replayed to the same fingerprint
maps/        map files: short<n>.txt (short version), std<n>.txt (--standard); the server picks by player count
docs/        design.md (the design doc), implementation-plan.md, plans/
```

`src/core` and `src/net` build into `build/libzh.a`; every program links it. Only `src/core` decides
what happens in the game, and it must stay deterministic (see the ground rules at the end).

### Try it by hand

Needs ncursesw (`sudo apt install libncurses-dev` on Debian/Ubuntu; macOS: `brew install ncurses`).

```sh
make
build/zh-server -n 4          # then type `start` to fill empty seats with bots
build/zh-client --name alice  # in another terminal (80x24 or larger, UTF-8)
```

The map is a graph of castles joined by roads: everyone starts with one 主城 and there are 5–6
neutral castles, each held by a neutral garrison. Clear a castle's garrison (or its owner's units)
and it is yours at once, with an intel card; every castle you own scores each second and grows a
unit every few seconds. For the first 60 s no one else may enter your 主城 (marches are turned back). A player left with no
castle and no unit is eliminated and watches the
rest of the match; the last one standing wins early, otherwise the highest score when time runs out
(docs/design.md R1–R7).

Keys: arrows or `hjkl` move the cursor; `Enter` on your own castle selects its units, `Enter` on a
neighbouring castle sends them (type `1`-`9` first to send only that many); `Esc` cancels; `q` quits. The bottom bar is the network status: tick, who we are waiting for, direct
peer links, the server's delay, the fingerprint check, and the round trip to every other player in
ms (`B12` = 12 ms to player B, `B-` = no link).

Over a LAN: start `zh-server` on one machine and point every client at its address
(`--server 192.168.x.y:7700`). Players must be able to reach each other directly (P2P), so each
client's listening port must not be blocked by a firewall. Whoever cannot link up with everyone
within 10 s is taken out (the client says why) and a bot takes the seat. Bots run on the server's
machine; the server tells remote players its LAN address for them.

Alliances and secret lines (R4, R6.4):

| Key | What |
|---|---|
| `p` then a letter | let that player join you (press again to take it back); this is also how you grant a request to join (R4.8), listed as 求盟 in the side panel |
| `a` | join the strongest other side in the cursor cell; if you are not there yet, march there and you join on arrival |
| `d` | defect: leave every alliance you are in; your units stay and fight the alliance on the spot, earn no merit, and everyone sees you for a while (R4.7) |
| `c` then a letter | open a secret line to that player, or hang up if you are already on one with them |
| `m` | type a line message (`Tab` cycles quick phrases using the cursor cell, `Enter` sends, `Esc` cancels) |

Allies show in a cell as `A3+B2`. Line text goes straight to the other player over the peer link,
never through the server; an idle line hangs up by itself.

Voice (R6.4, P1, experimental) has no key in either interface since 12/16; the code stays and only the
integration test turns it on (`--test-voice-bots`). It needs sox (`brew install sox` / `apt install sox`): the client runs
`rec` and `play` (8 kHz 8-bit mu-law, 8 KB/s) and sends 0.1 s frames straight to the other end of
the line. Voice is never copied to a tap. `ZH_VOICE_REC` / `ZH_VOICE_PLAY` replace the two commands
(run by `/bin/sh`; the integration test uses stand-ins).

Intel cards (R6.6): every castle you capture gives you a card (hand limit 2). The server rolls the
kind and tells only you; the side panel lists your hand.

| Key | What |
|---|---|
| `w` | 監視 the cursor cell: it and its neighbours are visible to you for a while, and the destinations of marches leaving them in that time show up in the log |
| `e` then two letters | 監聽 the line between those two players: their messages are copied to you; each of them may see "線路有雜音" |

Everyone sees that someone used a card, never which kind or on what. Card kinds, watch results
and tapped lines go through the server (the only thing it relays); the World never depends on
them, so lockstep and replay are unaffected. The server checks each use against the kinds it
dealt and each watched destination against the march's own commitment.


### Graphical client (raylib)

```sh
brew install raylib            # macOS; needs raylib 6.0 or newer (on Linux/WSL build it from source: see below)
make gui
build/zh-gui                   # main menu: 開始遊戲 (建立房間 / 加入房間), 設定, 離開
build/zh-gui --name alice --server 127.0.0.1:7700   # or skip the menu and connect straight away
build/zh-replay-gui game.zhlog # watch a recorded match in a window
```

**建立房間** runs `build/zh-server --room` for you in the background (5 or 15 minutes; its output
goes to `build/zh-server.log`). In the room the host picks the map and the number of seats (2 up to the
map's capitals; never fewer than the people already in), others see it change, someone joining a full room
adds a seat until the map's limit, and the host's **開始** fills the empty seats with bots (the same as
typing `start` at the server; `seats N` and `map ID` work there too). The lobby lists who has joined and
which nation each picked (`MSG_LOBBY`). **設定** has full screen (also `F11`), window size, volume and mute, your
default name and server, and the key list; it is kept in `~/.config/zongheng/gui.ini`. In a match,
`Esc` (with nothing selected) or the 選單 button opens a menu with 繼續 / 設定 / 離開; the match keeps running.
Running `zh-server` by hand in a terminal still works as before.

On Ubuntu or Windows (WSL 2 on Windows 11, whose windows open on the desktop), the distro's raylib is
too old; build 6.2 once (checked on Ubuntu 24.04 and 26.04):

```sh
sudo apt install -y build-essential cmake git libncurses-dev libx11-dev libxrandr-dev libxinerama-dev \
  libxcursor-dev libxi-dev libgl1-mesa-dev libasound2-dev libpulse-dev fonts-noto-cjk
git clone --depth 1 -b 6.2 https://github.com/raysan5/raylib.git /tmp/raylib && cd /tmp/raylib
cmake -B build -DBUILD_SHARED_LIBS=ON -DBUILD_EXAMPLES=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)" && sudo cmake --install build && sudo ldconfig
cd - && make gui
# one line: a server that fills the other seats with bots, and you in a window
((sleep 3; echo start) | build/zh-server -n 4 >/tmp/server.log 2>&1 &) && build/zh-gui --name me --server 127.0.0.1:7700
```

Over a LAN from WSL, other machines must reach your client directly: set `networkingMode=mirrored`
under `[wsl2]` in `%UserProfile%\.wslconfig`, run `wsl --shutdown`, and allow the client through the
Windows firewall.

Everything the terminal keys do works the same (arrows/`hjkl`, `Enter`, `1`-`9`, `Esc`, `a d p c m w e`, `q`),
plus the mouse:

| Mouse | What |
|---|---|
| drag from your castle to a neighbour | send units (50% or 100% of them: the 派 button or `/` switches) |
| left-click your castle, then a neighbour | send it; the `−`/`+`/全部 chooser under the castle or the wheel sets how many |
| right-click a castle | its actions: send, 結盟, 斥候 |
| side panel buttons | 結盟（seal badge = pending requests）/ 倒戈 / 遣使·密函 / 出兵 半數·全軍 / 斥候 / 細作; the 結盟 picker lists every player (allies, requests in seal red, one click asks or grants) |
| hand cards | click 監視 to watch the cursor region, 監聽 to choose two players |
| hover | region details, march destination and arrival time, full log lines |

`S` toggles sound (all effects are synthesized at start-up; no audio files). When the match ends the
results screen shows the podium, a score-over-time chart and per-player statistics; **觀看本局重播**
plays the match again inside the window from the client's own record (no server log needed), with
pause, speed, stepping, a draggable timeline and the spectator/player view toggle.

Fonts: the window looks for a CJK system font (PingFang, STHeiti, Arial Unicode on macOS; Noto Sans CJK,
WenQuanYi on Linux). Use `--font FILE` (or `ZH_FONT`) for another one. Typing Chinese in the 傳話 box
depends on the input method: raylib (GLFW) has no IME composition, so use the quick-phrase chips or paste
(⌘V / Ctrl+V). `--autoplay` lets the built-in bot play while the window shows the match (demos).
After changing interface text, `sh tools/gen_glyphs.sh` refreshes the font's preloaded characters.

### Parameter sandbox (zh-lab)

```sh
make gui
build/zh-lab                              # you play A against 3 bots on maps/short4.txt, no server
build/zh-lab -n 6 --standard              # other player count / the standard preset
build/zh-lab --params params/lab.txt      # start from a saved file; the panel saves back to it
build/zh-lab -m maps/sanguo7.txt -n 3     # start on another map
```

One process runs the engine: seat A takes the usual keys and mouse, the other seats are the built-in bot.
The **參數面板** (F1 or `` ` ``) lists every game parameter (march time, recruit time and size, HQ refill,
capture time, spawn interval, merit coefficient, match length, ...) with `−`/`+` (Shift: 10 steps). A change
applies from the next tick; a march keeps the arrival time it set out with, and 開局兵數 needs 重開本局.
Changed values show in gold. Buttons: pause, speed, A on autopilot, no fog, restart (same seed / new seed),
儲存 / 載入 (the `--params` file, `params/lab.txt` by default), 還原預設. Keys: `P` pause, `+`/`-` speed,
`R` restart with a new seed, `B` autopilot, `V` fog.
The **地圖** row steps through the lobby's maps (問鼎, 合縱, 棋枰, 赤壁, 會盟, 鴻門, and the `-m` file if it is
another one) and **人數** goes from 2 up to the map's capitals; either starts the match over on the new map.

Parameter files are `key = value` lines (`#` comments; times in seconds in steps of 0.25, scores in points);
a file may list only some keys. `params/short.txt` and `params/standard.txt` hold the presets for reference.
Limits: secret-line messages and intel cards need the server, so they do nothing here, and
`zh-server` does not read parameter files yet (both sides still derive them from the preset).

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

### LLM player (P2)

```sh
ant auth login                              # or: export ANTHROPIC_API_KEY=...
build/zh-server -n 6 --llm-bots 2           # the first 2 bots are played by Claude; type `start`
build/zh-client --bot --llm --name claude   # or one LLM player joining by itself
```

Every 8 s the player describes what it can see (its own fog-of-war view, scores, alliances,
recent secret-line messages) and `tools/llm_call.sh` asks Claude (curl + jq,
structured output; `ZH_LLM_MODEL` defaults to `claude-opus-5-5`, `ZH_LLM_EFFORT` to `low`) for this
round's actions: moves, allow/revoke, call/hang up, a line message, join, defect. They go
through the same command queue as a human's keys, so it cannot desync anything. If a call fails
(no credentials, timeout, refusal) the built-in bot plays until the next call works. Each call is
billed to your Claude account (about 40 calls per player in a 5-minute match).

### Spectator (5.12, P1)

```sh
build/zh-replay --watch 192.168.x.y:7700          # follow a match live in the terminal, no fog
build/zh-replay-gui --watch 192.168.x.y:7700      # ... in a window (for the projector)
build/zh-replay --watch 127.0.0.1:7700 --check    # headless: follow it to the end, print the fingerprint
```

A spectator connects to the server, not to the players: the server sends the setup (no addresses),
the command log so far, then every record as it logs it. It never sends commands, so nobody waits
for it; it runs each tick once every player's input is in, like the players do. Join at any time.
Space pauses (and catches up again), `v` toggles the fog of one player, Tab picks the player.

## Acceptance demo

See [docs/acceptance.md](docs/acceptance.md) for the 10-minute run sheet. Pre-recorded matches are in
`demo/replays/` (`tools/demo_record.sh` re-records them); `build/zh-replay --highlights FILE.zhlog`
lists fights, joins, defections and drops by tick. `tools/stress8.sh [TICKS]` runs an 8-player match
with a spectator, a kill+rejoin, a freeze and a kill, and checks that everyone agrees.

## Extension seams

See [docs/implementation-plan.md §3.8](docs/implementation-plan.md): full-state fingerprint, `engine_cmd_valid`, `MAX_ADJ` + `edge` lines in map files, and the shapes server/client code should follow (one send exit, one command queue, UI reads a published `World` copy on the main thread, `struct Room`).

## Ground rules for engine code

Integers only (scores in 0.01-point units), no `time()`/`rand()`/`malloc`, ties broken by lowest player id (R7.3). Break one and clients silently desync. Any change to engine behaviour or the wire format bumps `PROTO_VERSION`.
