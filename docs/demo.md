# Zongheng: Demo Guide

**English** · [中文](#縱橫展示指南)

This guide describes how to prepare and run a live demonstration of Zongheng over a LAN, and how to
show network scenarios that are hard to trigger on demand by using recorded matches.

## Preparation

- On every machine: build the latest code with `make` and check that `make test` passes.
- Graphical client: install raylib 6.0 or newer (on Ubuntu/WSL build 6.2 as described in the
  README), run `make gui`, and confirm that `build/zh-gui` and `build/zh-replay-gui` start with a
  working CJK font.
- Network: start a server on one machine and connect the others with `--server <IP>:7700`. If a
  client cannot link with every player, it shows a mesh-timeout message after 10 seconds and a bot
  takes its seat; check the firewall first.
- LLM player (optional): on the server machine run `ant auth login` (or set `ANTHROPIC_API_KEY`) and
  check that `build/zh-client --bot --llm --name llm` shows `[LLM]` messages.
- Stress check: `sh tools/stress8.sh` (about 6 minutes) must end with `stress8: ok`.
- Recorded matches: `sh tools/demo_record.sh` re-records `demo/replays/` (about 6 minutes).
- Projector: connect it to the server machine and run `build/zh-replay-gui --watch 127.0.0.1:7700`
  as the spectator view (no fog, so the audience sees the whole map).

## Suggested 10-minute run

| Time | What to show | Commands / screen |
|---|---|---|
| 0:00–1:00 | The game in one sentence and the architecture: P2P lockstep, mesh data plane, star control plane | [design.md §5.1](design.md#51-overview) |
| 1:00–1:30 | Start a server with seats for the human players; bots (optionally one LLM player) fill the rest | `build/zh-server -n 6 -t 720 --llm-bots 1`, then `start` |
| 1:30–4:30 | A live 3-minute match: the status bar (per-player latency and whom each client waits for), secret lines, alliances and defection, intel cards, drag-to-send, capital protection countdown | `build/zh-gui` on each machine; the projector shows the spectator |
| around 2:30 | **Live disconnect**: close one client. Other players see it marked offline and the match continues | close the window or Ctrl-C |
| around 3:00 | **Rejoin**: start the client again with the same name; it catches up and returns to the match | `build/zh-gui --name <same name> --server <IP>:7700` |
| 4:30–5:00 | Results: ranking, elimination order, score chart; replay the match from the results screen | results screen |
| 5:00–7:00 | **Recorded conflicts** that rarely occur live: simultaneous drops, partial delivery, backup relay, resynchronization | see below |
| 7:00–8:30 | Determinism: replay the server's command log to the same fingerprint the players reported; optionally a live desync and resync | `build/zh-replay --check --expect <fingerprint> game.zhlog` |
| 8:30–10:00 | Questions | — |

If time is short, drop the 7:00–8:30 segment first, then shorten the match to 2 minutes (`-t 480`).

## Recorded matches (`demo/replays/`)

Each `.zhlog` has a `.txt` next to it listing its highlights by tick (`zh-replay --highlights`).
While watching, `]` jumps 10 seconds forward, space pauses, and `v` switches between the spectator
view and one player's view.

| File | What it shows | How to view |
|---|---|---|
| `match6.zhlog` | A complete 6-player match: captures, alliances, defections, eliminations | `build/zh-replay-gui demo/replays/match6.zhlog` |
| `drop-two.zhlog` | Two players killed at once; the server handles both disconnects in turn (5.7) | jump to the *offline* tick in the `.txt` |
| `drop-partial.zhlog` | The last tick before a disconnect reached only some players: command query → fill the gap → one common offline tick | as above |
| `rejoin.zhlog` | A player disconnects and returns with the same name from the announced tick | the `.txt` lists the *offline* and *back* ticks |
| `spectate.zhlog` | The match a live spectator followed (the integration test checks that it reached the same fingerprint) | play to the end |
| `relay.server.txt` | Only the A–D link is cut while both players stay online; the server relays instead of declaring anyone offline | open the text file (relayed commands are not part of the command log) |
| `resync4.server.txt` | One client computes incorrectly; the server takes the majority's world and sends it to that client | search for `DESYNC` and `resync` |
| `resync2.server.txt` | A 1:1 tie; the server replays its own command log to decide | search for `no majority` |

## Live desync and relay (optional, about 1 minute)

```sh
build/zh-server -n 4 -t 240 --autostart --test-corrupt-bot 2:100 &
build/zh-replay --watch 127.0.0.1:7700
```

At tick 100, bot 2 deliberately alters its own score by 0.01. The next consistency check reports
`DESYNC`; the server sends the majority's world to that bot, all fingerprints agree again, and the
match ends with `AGREE`. Adding `--test-cut-bot 2:80` to the same server demonstrates the backup
relay.

---
---

<a id="縱橫展示指南"></a>

# 縱橫：展示指南

[English](#zongheng-demo-guide) · **中文**

本指南說明如何在區域網路上準備並進行《縱橫》的現場展示，以及如何用預錄的對局展示難以在現場觸發的網路情境。

## 事前準備

- 每台電腦：以 `make` 編譯最新版本，確認 `make test` 全部通過。
- 圖形版：安裝 raylib 6.0 以上（Ubuntu／WSL 依 README 自行編譯 6.2），執行 `make gui`，確認 `build/zh-gui` 與 `build/zh-replay-gui` 能啟動且中文字型正常。
- 網路：在一台電腦啟動 server，其他電腦以 `--server <IP>:7700` 連線。若有 client 無法與所有玩家互連，10 秒後會顯示互連逾時的原因，座位由電腦玩家接手；請先檢查防火牆。
- LLM 玩家（選用）：在 server 那台電腦執行 `ant auth login`（或設定 `ANTHROPIC_API_KEY`），確認 `build/zh-client --bot --llm --name llm` 會顯示 `[LLM]` 訊息。
- 壓力測試：`sh tools/stress8.sh`（約 6 分鐘），最後一行應為 `stress8: ok`。
- 預錄對局：`sh tools/demo_record.sh` 重新錄製 `demo/replays/`（約 6 分鐘）。
- 投影：投影機接在 server 那台電腦，執行 `build/zh-replay-gui --watch 127.0.0.1:7700` 作為觀戰畫面（沒有迷霧，觀眾可看到全場）。

## 建議的 10 分鐘流程

| 時間 | 展示內容 | 指令／畫面 |
|---|---|---|
| 0:00–1:00 | 一句話介紹遊戲與架構：P2P lockstep，資料面 mesh、控制面星狀 | [design.md 5.1](design.md#51-總覽) |
| 1:00–1:30 | 啟動 server，保留真人座位，其餘由電腦玩家（可含 1 位 LLM 玩家）補上 | `build/zh-server -n 6 -t 720 --llm-bots 1`，再輸入 `start` |
| 1:30–4:30 | 實際對戰 3 分鐘：狀態列（每位玩家的延遲、正在等誰）、密線、結盟與倒戈、情報卡、拖曳出兵、主城保護倒數 | 每台執行 `build/zh-gui`；投影為觀戰畫面 |
| 約 2:30 | **現場斷線**：關掉一台 client，其他人看到該玩家離線，對局不中斷 | 關閉視窗或 Ctrl-C |
| 約 3:00 | **重新連線**：以相同名稱再次啟動，追上進度後回到場上 | `build/zh-gui --name <同名> --server <IP>:7700` |
| 4:30–5:00 | 結算：排名、淘汰順序、分數走勢；在結算畫面重播本局 | 結算畫面 |
| 5:00–7:00 | **預錄的衝突**（現場不一定遇得到）：同時斷線、部分送達、備援 relay、resync | 見下節 |
| 7:00–8:30 | 決定性：以 server 的指令紀錄重播，得到與玩家相同的 fingerprint；可另外現場示範 desync 與 resync | `build/zh-replay --check --expect <fingerprint> game.zhlog` |
| 8:30–10:00 | 問答 | — |

時間不足時，先省略 7:00–8:30，再把對戰縮短為 2 分鐘（`-t 480`）。

## 預錄對局（`demo/replays/`）

每個 `.zhlog` 旁的 `.txt` 依拍列出精彩時刻（`zh-replay --highlights`）。觀看時按 `]` 快轉 10 秒、空白鍵暫停、`v` 切換觀戰或單一玩家視角。

| 檔案 | 展示內容 | 觀看方式 |
|---|---|---|
| `match6.zhlog` | 6 人完整對局：奪城、結盟、倒戈、淘汰 | `build/zh-replay-gui demo/replays/match6.zhlog` |
| `drop-two.zhlog` | 兩位玩家同時斷線，server 依序處理兩次斷線（5.7） | 跳到 `.txt` 中的 offline 那一拍 |
| `drop-partial.zhlog` | 斷線前最後一拍只送到部分玩家：指令詢問 → 補齊缺漏 → 統一離線拍 | 同上 |
| `rejoin.zhlog` | 玩家斷線後以相同名稱回到場上，從宣告的那一拍起計入 | `.txt` 列出 offline 與 back 兩個時刻 |
| `spectate.zhlog` | 觀戰程式即時跟隨的那一局（整合測試確認觀戰端得到相同 fingerprint） | 播放到最後 |
| `relay.server.txt` | 只切斷 A–D 一條 link、兩人仍在線：server 改為 relay，不判定離線 | 直接開啟文字檔（relay 的指令不會出現在指令紀錄中） |
| `resync4.server.txt` | 一台 client 算錯：server 採用多數方的世界狀態並交給算錯的 client | 搜尋 `DESYNC` 與 `resync` |
| `resync2.server.txt` | 1:1 平手：server 以自己的指令紀錄重算來裁決 | 搜尋 `no majority` |

## 現場示範 desync 與 relay（選用，約 1 分鐘）

```sh
build/zh-server -n 4 -t 240 --autostart --test-corrupt-bot 2:100 &
build/zh-replay --watch 127.0.0.1:7700
```

第 100 拍時，2 號電腦玩家故意把自己的分數改動 0.01，下一次狀態比對就會出現 `DESYNC`；server 把多數方的世界狀態送給它，所有 fingerprint 再次一致，對局以 `AGREE` 結束。在同一個 server 加上 `--test-cut-bot 2:80` 可以示範備援 relay。
