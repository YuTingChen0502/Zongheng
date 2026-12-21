# Zongheng 縱橫

**English** · [中文](#中文說明)

Zongheng is a real-time diplomacy and strategy game for 2–8 players over a local network. Players
capture castles, form alliances that no rule can enforce, negotiate over private secret lines, and
decide when to betray their allies. A match lasts 5 minutes (short preset) or 15 minutes (standard
preset).

The game is built in C11 on a **peer-to-peer deterministic lockstep** architecture: every client
runs the complete rules engine, players exchange only their commands over a full mesh of TCP
links, and a lightweight server handles matchmaking, disconnect arbitration, consistency checks,
the command log, intel cards and rejoining.

- Design specification (rules, parameters, network architecture): [docs/design.md](docs/design.md)
- Balance study (simulation results per map and player count): [docs/balance.md](docs/balance.md)
- Demo guide and recorded matches: [docs/demo.md](docs/demo.md)

## Features

- **Real-time diplomacy.** Alliances share vision and let members pass through each other's
  castles, but there is only one winner. Defecting turns your units on your former allies on the
  spot, at the cost of earning no merit and being revealed to everyone for a while.
- **Fog of war with real secrets.** March destinations are hidden behind a cryptographic
  commitment until arrival; secret-line messages travel directly between the two players; intel
  card kinds are known only to their holder.
- **Deterministic lockstep.** Integer-only engine, shared seed, fixed tie-break order and periodic
  world fingerprints guarantee that every client computes the same match.
- **Robust networking.** Partial-delivery-safe disconnect handling, backup relay through the server
  when a single peer link fails, automatic resynchronization after a desync, and rejoin with the
  same name.
- **Replay and spectating.** Every match is logged and can be replayed bit-for-bit; spectators can
  follow a live match without fog.
- **Two interfaces.** A terminal client (ncurses) and a graphical client (raylib) with lobby,
  settings, sound, historical maps and an animated match intro.
- **Computer players.** Built-in bots fill empty seats; an optional LLM player can negotiate over
  secret lines.

## Build

Requirements: a C11 compiler and `make` on Linux or macOS, and ncurses for the terminal client.
The graphical client additionally needs raylib 6.0 or newer (see below).

```sh
make          # build/libzh.a, server, clients, tools and tests (plus the GUI when raylib is found)
make test     # unit tests (AddressSanitizer and UBSan enabled by default)
make itest    # integration tests: real server and 2/4/8 bot clients over TCP, disconnect and rejoin
              # scenarios; every match is replayed from its log to the same fingerprint (~13 min)
make SAN=     # build without sanitizers
make gui      # build/zh-gui and build/zh-replay-gui only
build/zh-sim -n 6 -g 2000   # balance simulator: 2000 bot-only matches through the engine
```

## Quick start

Terminal client (needs ncursesw: `sudo apt install libncurses-dev` on Debian/Ubuntu,
`brew install ncurses` on macOS):

```sh
make
build/zh-server -n 4          # then type `start` to fill the empty seats with bots
build/zh-client --name alice  # in another terminal (80x24 or larger, UTF-8)
```

Graphical client:

```sh
build/zh-gui                  # main menu: create or join a room, settings, quit
build/zh-gui --name alice --server 127.0.0.1:7700   # or connect directly
```

**Over a LAN**, start `zh-server` on one machine and point every client at it with
`--server 192.168.x.y:7700`. Because players connect to each other directly, each client's
listening port must be reachable through the firewall. A client that cannot link with every other
player within 10 seconds is removed with an explanation and a bot takes the seat. Bots run on the
server's machine; the server rewrites their address to its LAN address for remote players.

## How to play

The map is a graph of castles joined by roads. Each player starts with a capital; the remaining
castles are held by neutral garrisons. Clear a castle's defenders and it is yours immediately,
together with an intel card. Every castle you own scores points each second and trains new units.
For the first 60 seconds no other player may enter your capital. A player with no castles and no
units is eliminated and continues as a spectator. The last player standing wins early; otherwise
the highest score when time runs out wins. During the final phase all scoring is doubled.

Castle types: the **capital**; a **pass** that guards each capital (defenders fight at 150%); a
central **stronghold** with a large garrison, triple score and double training speed; and ordinary
castles that may carry a specialty: **barracks** (holds up to 40 units), **fortress** (defenders at
125%) or **prosperous** (double score, larger garrison).

### Terminal controls

| Key | Action |
|---|---|
| arrows / `hjkl` | move the cursor |
| `Enter` on your castle, then on a target | select its units and send them (type `1`–`9` first to send only that many) |
| `Esc` / `q` | cancel / quit |
| `p` then a letter | grant (or revoke) an alliance with that player; also accepts a pending alliance request |
| `a` | join the strongest other side in the cursor cell (marching there first if needed) |
| `d` | defect: leave your alliance and fight your former allies where you stand |
| `c` then a letter | open a secret line to that player, or hang up |
| `m` | write a message on the open line (`Tab` cycles quick phrases, `Enter` sends) |
| `w` | use a **Scout** card on the cursor cell: see it and its neighbours, including march destinations, for a while |
| `e` then two letters | use a **Spy** card on the line between two players: their messages are copied to you; each of them may notice "noise on the line" |

The bottom bar is the network status: current tick, which player the client is waiting for,
direct peer links, server delay, the consistency check, and the round-trip time to every other
player in milliseconds (`B12` = 12 ms to player B, `B-` = no link).

### Graphical client

All terminal keys work in the window as well, plus the mouse:

| Mouse | Action |
|---|---|
| drag from your castle to another castle | send half or all of its units (toggle with the send button or `/`) |
| click your castle, then a target | send; the `−` / `+` / all chooser or the wheel sets the count |
| click a distant castle | expedition: units travel leg by leg through your own castles |
| right-click a castle | its actions: send, ally, scout |
| side-panel buttons | Alliance (a seal badge counts pending requests), Defect, Envoy (secret line), Send half/all, Scout, Spy |
| hover | castle details, march destination and arrival time, full log lines |

**Create Room** (建立房間) starts `zh-server --room` in the background. In the lobby the host
chooses the map and the number of seats, players pick their nation, and the host's **Start**
fills empty seats with bots. **Settings** (設定) covers display, sound, default name and server,
and the key list; it is stored in `~/.config/zongheng/gui.ini`. During a match `Esc` opens the
menu while the match keeps running. The results screen shows the podium, a score chart and
per-player statistics, and can replay the match from the client's own record.

Fonts: the window uses a CJK system font (PingFang, STHeiti or Arial Unicode on macOS; Noto Sans
CJK or WenQuanYi on Linux), or `--font FILE`. After changing interface text, run
`sh tools/gen_glyphs.sh` to refresh the preloaded glyphs.

**raylib on macOS:** `brew install raylib`, then `make gui`.

**raylib on Ubuntu or Windows (WSL 2 on Windows 11):** the distribution's package is too old, so
build 6.2 once:

```sh
sudo apt install -y build-essential cmake git libncurses-dev libx11-dev libxrandr-dev libxinerama-dev \
  libxcursor-dev libxi-dev libgl1-mesa-dev libasound2-dev libpulse-dev fonts-noto-cjk
git clone --depth 1 -b 6.2 https://github.com/raysan5/raylib.git /tmp/raylib && cd /tmp/raylib
cmake -B build -DBUILD_SHARED_LIBS=ON -DBUILD_EXAMPLES=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)" && sudo cmake --install build && sudo ldconfig
cd - && make gui
# a server that fills the other seats with bots, and you in a window
((sleep 3; echo start) | build/zh-server -n 4 >/tmp/server.log 2>&1 &) && build/zh-gui --name me --server 127.0.0.1:7700
```

For LAN play from WSL, set `networkingMode=mirrored` under `[wsl2]` in `%UserProfile%\.wslconfig`,
run `wsl --shutdown`, and allow the client through the Windows firewall.

## Tools

### Replay

The server writes every match to a command log (`game.zhlog` by default, `-o` to change it): seed,
parameters, map, every player's commands for every tick, and offline/online markers. `zh-replay`
feeds the log through the same engine, so the match plays out exactly as it did.

```sh
build/zh-replay game.zhlog                       # watch it in the terminal
build/zh-replay-gui game.zhlog                   # watch it in a window
build/zh-replay --check game.zhlog               # headless: final fingerprint and scores
build/zh-replay --check --expect 72030d14db488d8f game.zhlog   # exit status 2 if it differs
build/zh-replay --check --until 400 game.zhlog   # stop at tick 400 (bisecting a desync)
build/zh-replay --highlights game.zhlog          # list fights, alliances, defections and drops by tick
```

Space pauses, `+`/`-` change speed (0.25× to 16×), `,`/`.` step one tick, `[`/`]` jump 10 seconds,
`v` switches between the spectator view and a single player's view, and `Tab` picks the player.

### Spectator

```sh
build/zh-replay --watch 192.168.x.y:7700          # follow a live match in the terminal, no fog
build/zh-replay-gui --watch 192.168.x.y:7700      # ... in a window (suitable for a projector)
build/zh-replay --watch 127.0.0.1:7700 --check    # headless: follow to the end, print the fingerprint
```

A spectator connects to the server, never to the players. It sends no commands, so nobody waits
for it, and it can join at any time.

### Parameter sandbox (zh-lab)

Built together with the graphical client (`make gui`).

```sh
build/zh-lab                              # you play seat A against 3 bots, no server needed
build/zh-lab -n 6 --standard              # another player count / the standard preset
build/zh-lab --params params/lab.txt      # start from a saved parameter file
build/zh-lab -m maps/sanguo7.txt -n 3     # start on another map
```

A single process runs the engine. The parameter panel (`F1` or `` ` ``) lists every game parameter
with `−`/`+` controls; changes apply from the next tick. Other controls: `P` pause, `+`/`-` speed,
`R` restart with a new seed, `B` autopilot, `V` toggle fog. Parameter files are `key = value` lines;
`params/short.txt` and `params/standard.txt` contain the two presets. Secret lines and intel cards
need the server and are inactive in the sandbox.

### LLM player (optional)

```sh
ant auth login                              # or: export ANTHROPIC_API_KEY=...
build/zh-server -n 6 --llm-bots 2           # the first 2 bots are LLM players; type `start`
build/zh-client --bot --llm --name llm      # or a single LLM player joining by itself
```

Every 8 seconds the player describes its own fog-of-war view, scores, alliances and recent
secret-line messages, and `tools/llm_call.sh` asks the Claude API for this round's actions (moves,
alliance requests, secret-line calls and messages, joining, defecting). Actions go through the same
command queue as a human's keys, so they cannot cause a desync. If a call fails, the built-in bot
plays until the next call succeeds. `ZH_LLM_MODEL` and `ZH_LLM_EFFORT` select the model and effort.

## Repository layout

```
src/
  core/      rules engine and pure helpers (no sockets, clock or threads): engine, map, params,
             rng (splitmix64), sha256, cmdlog, bot_brain, worldio (world serialization)
  net/       framing (1-byte type + 2-byte length), protocol encoding, sockets, buffers
  server/    zh-server: connection loop, lobby, disconnect handling, rejoin, intel cards,
             log writer thread, timer thread, spectators
  client/    zh-client / zh-gui: network thread, tick thread, bot, LLM player, intel, rejoin, resync
  ui/        ui.h (interface boundary), playback (replay core), curses/ (terminal), gui/ (raylib)
tools/       zh-replay, zh-sim, zh-lab, map generator, demo and stress scripts
tests/
  unit/        one test_*.c per module, including the conflict scenarios from the design doc
  integration/ itest.sh: real server and bots over TCP, disconnects, rejoins, replay verification
maps/        castle-graph maps: short<n>.txt, std<n>.txt and the historical maps
params/      parameter presets
demo/        recorded matches for demonstrations
docs/        design specification, balance study, demo guide
```

`src/core` and `src/net` build into `build/libzh.a`, which every program links. Only `src/core`
decides what happens in the game.

## Engine ground rules

The engine must stay deterministic on every machine:

- integers only (scores in units of 0.01 points); no floating point;
- no `time()`, `rand()` or `malloc`; all randomness comes from the shared seed (splitmix64);
- no ordering by pointer address; ties are broken by the lowest player id (rule R7.3);
- any change to engine behaviour or the wire format increments `PROTO_VERSION`, and the server
  refuses clients with a different version.

## Credits

Zongheng was developed as a network programming course project by 游閔皓, 陳宥廷 and 黃奕淇.
The architecture follows the deterministic lockstep model described in *1500 Archers on a 28.8*
(Bettner & Terrano, 2001) and Glenn Fiedler's articles on game networking; the game design draws
on *Diplomacy* and *Subterfuge*. See [docs/design.md](docs/design.md#8-references) for the full
references.

---

<a id="中文說明"></a>

# 縱橫 Zongheng（中文說明）

[English](#zongheng-縱橫) · **中文**

《縱橫》是一款在區域網路上進行的即時外交策略遊戲，支援 2 到 8 人。玩家奪取城池、締結沒有強制力的同盟、透過私下的密線談判，並決定何時背叛盟友。一局 5 分鐘（縮短版）或 15 分鐘（標準版）。

遊戲以 C11 實作，採用 **P2P deterministic lockstep** 架構：每台 client 都執行完整的規則引擎，玩家之間以 TCP 全互連（mesh）只交換指令；server 負責配對、斷線仲裁、狀態比對、指令紀錄、情報卡與重新連線。

- 設計規格（規則、參數、網路架構）：[docs/design.md](docs/design.md)
- 平衡分析（各地圖與人數的模擬結果）：[docs/balance.md](docs/balance.md)
- 展示指南與預錄對局：[docs/demo.md](docs/demo.md)

## 特色

- **即時外交**：盟友共用視野、可以通過彼此的城池，但最後只有一個贏家。倒戈會讓你的部隊當場與前盟友交火，代價是不得戰功，並在一段時間內全場曝光。
- **真正保密的戰爭迷霧**：行軍目的地以密碼學承諾（commitment）隱藏到抵達為止；密線訊息只在兩位玩家之間直接傳送；情報卡種類只有持有者知道。
- **Deterministic lockstep**：引擎只用整數、共用亂數種子、固定的平手順序，並定期比對世界狀態的 fingerprint，確保每台 client 算出完全相同的對局。
- **強固的網路處理**：能處理部分送達（partial delivery）的斷線仲裁、單一 P2P link 中斷時經 server relay、狀態不一致時自動 resync，以及同名重新連線（rejoin）。
- **重播與觀戰**：每局都有完整紀錄，可以逐位元重現；觀戰者能在沒有迷霧的情況下即時觀看。
- **兩種介面**：終端機版（ncurses）與圖形版（raylib），圖形版包含大廳、設定、音效、歷史地圖與開局導覽。
- **電腦玩家**：內建電腦玩家自動補滿空位；另可選用能在密線上談判的 LLM 玩家。

## 編譯

需求：Linux 或 macOS 上的 C11 編譯器與 `make`；終端機版需要 ncurses。圖形版另外需要 raylib 6.0 以上（見下文）。

```sh
make          # 產生 build/libzh.a、server、client、工具與測試（找到 raylib 時一併編譯圖形版）
make test     # 單元測試（預設開啟 AddressSanitizer 與 UBSan）
make itest    # 整合測試：真實的 server 與 2/4/8 個電腦玩家經 TCP 對戰，含斷線與重連情境；
              # 每局都從紀錄重播並比對 fingerprint（約 13 分鐘）
make SAN=     # 不開 sanitizer
make gui      # 只編譯 build/zh-gui 與 build/zh-replay-gui
build/zh-sim -n 6 -g 2000   # 平衡模擬：電腦玩家直接透過引擎打 2000 局
```

## 快速開始

終端機版（需要 ncursesw：Debian/Ubuntu 用 `sudo apt install libncurses-dev`，macOS 用 `brew install ncurses`）：

```sh
make
build/zh-server -n 4          # 再輸入 `start`，空位由電腦玩家補上
build/zh-client --name alice  # 在另一個終端機執行（80x24 以上、UTF-8）
```

圖形版：

```sh
build/zh-gui                  # 主選單：建立或加入房間、設定、離開
build/zh-gui --name alice --server 127.0.0.1:7700   # 或直接連線
```

**區域網路對戰**：在一台電腦上啟動 `zh-server`，其他 client 以 `--server 192.168.x.y:7700` 連線。玩家之間會直接互連，所以每台 client 的監聽 port 不能被防火牆擋住。10 秒內無法與所有玩家互連的 client 會被移出並看到原因，座位由電腦玩家接手。電腦玩家執行在 server 那台電腦上，server 會把它們的位址改成區網位址告訴遠端玩家。

## 玩法

地圖是由道路連接的城池網路。每位玩家開局擁有一座主城，其餘城池由中立守軍駐守。清光一座城的守軍就立即佔領，並獲得一張情報卡。每座城每秒為城主得分並自動徵兵。開局 60 秒內，其他玩家不能進入你的主城。失去所有城池且沒有任何部隊的玩家遭到淘汰，轉為觀戰。只剩一位玩家時提前獲勝；否則時間到時積分最高者獲勝。最後階段（收網）所有得分加倍。

城池種類：**主城**；守護每座主城的**關隘**（守方戰力 150%）；位於中央、守軍多、得分三倍且徵兵速度加倍的**重鎮**；以及可能帶有特產的一般城池：**兵營**（最多囤 40 人）、**要塞**（守方戰力 125%）、**富庶**（得分兩倍、守軍較多）。

### 終端機版操作

| 按鍵 | 動作 |
|---|---|
| 方向鍵／`hjkl` | 移動游標 |
| 在自己的城按 `Enter`，再到目標按 `Enter` | 選取部隊並出兵（先按 `1`–`9` 只派出該數量） |
| `Esc`／`q` | 取消／離開 |
| `p` 加字母 | 准許（或撤回）與該玩家結盟；也用來接受對方的求盟 |
| `a` | 加入游標所在城池中最強的另一方（不在那裡時先行軍過去） |
| `d` | 倒戈：退出同盟，在原地與前盟友交火 |
| `c` 加字母 | 向該玩家開啟密線，或掛斷 |
| `m` | 在密線上傳訊息（`Tab` 切換快捷短句，`Enter` 送出） |
| `w` | 對游標所在城池使用**斥候**卡：一段時間內看得到該城與相鄰城池，包括行軍目的地 |
| `e` 加兩個字母 | 對兩位玩家之間的密線使用**細作**卡：他們的訊息會複製給你；兩人各有機率看到「線路有雜音」 |

底部是網路狀態列：目前的 tick、正在等待哪位玩家、P2P 直連數、server 延遲、狀態比對結果，以及到每位玩家的來回延遲（毫秒；`B12` 表示到 B 玩家 12 ms，`B-` 表示沒有連線）。

### 圖形版

終端機版的按鍵在視窗中同樣可用，另外支援滑鼠：

| 滑鼠 | 動作 |
|---|---|
| 從自己的城拖曳到另一座城 | 派出一半或全部兵力（用出兵按鈕或 `/` 切換） |
| 點自己的城，再點目標 | 出兵；用城下的 `−`／`+`／全軍或滾輪調整數量 |
| 點較遠的城 | 遠征：部隊經由自己的城池一段一段前進 |
| 右鍵點城 | 該城的動作：出兵、結盟、斥候 |
| 右側欄按鈕 | 結盟（朱印數字是待回應的求盟）、倒戈、遣使（密線）、出兵半數／全軍、斥候、細作 |
| 滑鼠停留 | 城池資訊、行軍目的地與抵達時間、完整的戰報 |

**建立房間**會在背景啟動 `zh-server --room`。在大廳中，房主選擇地圖與人數，玩家選擇勢力，房主按**開始**後空位由電腦玩家補上。**設定**包含畫面、音效、預設名稱與 server、按鍵說明，儲存在 `~/.config/zongheng/gui.ini`。對局中按 `Esc` 開啟選單，對局不會暫停。結算畫面顯示排名、分數走勢與各玩家統計，並可用 client 自己的紀錄重播本局。

字型：視窗使用系統的中日韓字型（macOS 的 PingFang、STHeiti 或 Arial Unicode；Linux 的 Noto Sans CJK 或文泉驛），或以 `--font FILE` 指定。修改介面文字後，執行 `sh tools/gen_glyphs.sh` 更新預載字元。

**macOS 安裝 raylib**：`brew install raylib`，再執行 `make gui`。

**Ubuntu 或 Windows（Windows 11 的 WSL 2）安裝 raylib**：套件庫的版本太舊，需要自行編譯 6.2，指令見上方英文版的程式碼區塊（兩種語言共用同一組指令）。從 WSL 進行區網對戰時，在 `%UserProfile%\.wslconfig` 的 `[wsl2]` 下設定 `networkingMode=mirrored`，執行 `wsl --shutdown`，並在 Windows 防火牆允許 client。

## 工具

- **重播**：server 把每局寫入指令紀錄（預設 `game.zhlog`，可用 `-o` 指定），包含種子、參數、地圖、每位玩家每個 tick 的指令，以及離線／上線標記。`zh-replay` 以同一套引擎重算，完整重現對局。`--check` 無畫面輸出最終 fingerprint，`--expect` 不符時回傳 2，`--until` 停在指定 tick，`--highlights` 列出交火、結盟、倒戈與斷線的時間點。播放時空白鍵暫停、`+`/`-` 調速、`,`/`.` 逐 tick、`[`/`]` 跳 10 秒、`v` 切換觀戰／玩家視角、`Tab` 選玩家。
- **觀戰**：`zh-replay --watch HOST:PORT`（圖形版 `zh-replay-gui --watch`）連到 server 即時觀看，沒有迷霧，適合投影。觀戰程式只連 server、不送指令，因此沒有人需要等它，也可以中途加入。
- **參數沙盒 `zh-lab`**（隨圖形版一起編譯）：單一程式執行引擎，你操作 A 座位，其餘由電腦玩家操作，不需要 server。參數面板（`F1` 或 `` ` ``）可即時調整每個遊戲參數；`P` 暫停、`+`/`-` 調速、`R` 換種子重開、`B` 自動操作、`V` 切換迷霧。參數檔為 `key = value` 格式，`params/short.txt` 與 `params/standard.txt` 是兩種預設。
- **LLM 玩家（選用）**：`zh-server --llm-bots N` 讓前 N 個電腦玩家改由 LLM 操作，或用 `zh-client --bot --llm` 單獨加入。每 8 秒把該玩家看得到的局面（含迷霧）、積分、同盟與最近的密線對話交給 `tools/llm_call.sh` 呼叫 Claude API，取得本輪動作。動作與真人按鍵走同一個指令佇列，因此不會造成不同步；呼叫失敗時由內建電腦玩家代打。需要 `ant auth login` 或 `ANTHROPIC_API_KEY`。

## 目錄結構

- `src/core/`：規則引擎與純函式工具（不碰 socket、時鐘與 thread）
- `src/net/`：訊息 framing（1 byte 種類＋2 bytes 長度）、協定編碼、socket
- `src/server/`：zh-server（連線迴圈、大廳、斷線處理、重連、情報卡、紀錄 thread、計時 thread、觀戰）
- `src/client/`：zh-client／zh-gui（網路 thread、tick thread、電腦玩家、LLM 玩家、情報、重連、resync）
- `src/ui/`：介面邊界 `ui.h`、重播核心、終端機版與圖形版
- `tools/`、`tests/`、`maps/`、`params/`、`demo/`、`docs/`：工具、單元與整合測試、地圖、參數預設、預錄對局、文件

`src/core` 與 `src/net` 編成 `build/libzh.a`，所有程式都連結它；只有 `src/core` 決定遊戲中發生的事。

## 引擎的基本規範

引擎必須在每台電腦上算出相同結果：

- 只用整數（積分以 0.01 分為單位），不用浮點數；
- 不用 `time()`、`rand()`、`malloc`；所有隨機都來自共同種子（splitmix64）；
- 不依指標位址排序；平手一律由玩家編號小者優先（規則 R7.3）；
- 引擎行為或傳輸格式有任何改變都要遞增 `PROTO_VERSION`，server 會拒絕版本不同的 client。

## 致謝

《縱橫》是網路程式設計課程的專題，由游閔皓、陳宥廷、黃奕淇開發。架構參考《1500 Archers on a 28.8》（Bettner & Terrano, 2001）提出的 deterministic lockstep 模型與 Glenn Fiedler 的遊戲網路文章；遊戲設計參考 *Diplomacy* 與 *Subterfuge*。完整參考資料見 [docs/design.md](docs/design.md#8-references)。
