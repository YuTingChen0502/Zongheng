# 驗收準備（12/17，EC324，每組 10 分鐘）

評分：分工／創意／難度 40%，功能完成度與強固性 40%（助教依先前的問卷檢查）。設計依據見 [design.md](design.md)；這份文件只管「當天怎麼展示」。

## 一、事前準備（前一天做完）

- [ ] 三台電腦都 `git pull` 到最新的 main，`make` 能編，`make test` 全過。
- [ ] Mac 上 `brew install raylib`（需要 6.0 以上；Windows 用 WSL 2，照 README 的步驟自己編 raylib 6.2）後 `make gui`，確認 `build/zh-gui` 和 `build/zh-replay-gui` 開得起來、中文字型正常。
- [ ] 三台電腦在同一個網路互連實測一次：一台開 server，另外兩台用 `--server <IP>:7700` 加入。如果有人連不上，10 秒後會看到「互連逾時」的原因，並由電腦玩家補位；先查防火牆。
- [ ] 要展示語音密線：兩台裝 sox（`brew install sox`），先確認麥克風權限。
- [ ] 要展示 LLM 玩家：在跑 server 的電腦上 `ant auth login`（或設 `ANTHROPIC_API_KEY`），並且跑一次 `build/zh-client --bot --llm --name claude`，確認畫面上有 `[LLM]` 的盤算訊息。
- [ ] `sh tools/stress8.sh` 跑一次（約 6 分鐘），最後一行要是 `stress8: ok`。
- [ ] `sh tools/demo_record.sh` 重錄 `demo/replays/`（約 6 分鐘），確認 `.txt` 裡列出的高光時刻還在。
- [ ] 投影：server 那台接投影機，開 `build/zh-replay-gui --watch 127.0.0.1:7700` 當觀戰畫面（沒有迷霧，台下看得到全場）。

## 二、10 分鐘流程

| 時間 | 誰 | 做什麼 | 指令／畫面 |
|---|---|---|---|
| 0:00–1:00 | 陳宥廷 | 一句話介紹遊戲＋架構投影片（P2P lockstep：資料面 mesh、控制面星狀） | `zongheng-architecture.pptx` |
| 1:00–1:30 | 黃奕淇 | 開 server，留 3 個座位給真人，其他由電腦玩家（含 1 個 LLM）補 | `build/zh-server -n 6 -t 720 --llm-bots 1`，人到齊後輸入 `start` |
| 1:30–4:30 | 三人 | 實際對戰 3 分鐘（720 拍）。邊玩邊指給助教看：狀態列每人延遲與「等待誰」；密線（`c`＋字母、`m` 傳話，LLM 玩家會回話）；聯手 `p`／`a`、倒戈 `d`；情報卡 `w`／`e`（每奪一座城拿一張）；拖曳拉線派兵、奪下中立城 | 三台各開 `build/zh-gui`；投影是觀戰畫面 |
| 2:30 左右 | 游閔皓 | **現場斷線**：直接關掉自己的程式。其他人畫面出現「離線」，對局不中斷 | 關視窗或 Ctrl-C |
| 3:00 左右 | 游閔皓 | **重連**：用同一個名字再開，追上紀錄後回到場上 | `build/zh-gui --name <同名> --server <IP>:7700` |
| 4:30–5:00 | 陳宥廷 | 結算：排名、淘汰順序、分數走勢；按「觀看本局重播」。如果有人在對戰中被淘汰，指給助教看他的畫面轉成觀戰視角 | 結算畫面 |
| 5:00–7:00 | 黃奕淇 | **預錄的衝突**（現場不一定碰得到）：兩人同時斷線、最後一拍只送到部分人；server 端的備援轉送與對帳同步紀錄 | 見第三節 |
| 7:00–8:30 | 游閔皓 | 決定性：用 server 的指令紀錄重算，得到和玩家一模一樣的指紋；對帳失敗的現場示範 | `build/zh-replay --check --expect <指紋> game.zhlog`；第四節 |
| 8:30–10:00 | 三人 | 分工（第五節）與問答 | — |

時間不夠時的取捨：先砍 7:00–8:30，再把對戰縮成 2 分鐘（`-t 480`）。

## 三、預錄的衝突（demo/replays/）

每個 `.zhlog` 旁邊的 `.txt` 是 `zh-replay --highlights` 列出的時刻。看重播時按 `]` 可以每次快轉 10 秒；空白鍵暫停；`v` 切換全知視角或某位玩家的視角。

| 檔案 | 展示什麼 | 怎麼看 |
|---|---|---|
| `drop-two.zhlog` | 兩人同時被殺掉，server 依序處理兩次斷線（5.7） | `build/zh-replay-gui demo/replays/drop-two.zhlog`，跳到 `.txt` 的 offline 那一拍 |
| `drop-partial.zhlog` | 斷線前最後一拍只送到部分玩家：指令詢問→補洞→統一離線拍 | 同上；server 端訊息在 itest 輸出的 `our copies reached tick ..., 1 command tick(s) relayed` |
| `rejoin.zhlog` | 斷線後用同名重連，從宣告的那一拍回到場上 | `.txt` 裡有 offline 和 back 兩個時刻 |
| `match6.zhlog` | 6 位電腦玩家打完整一局：奪城、聯手、倒戈（倒戈當場交火）、淘汰 | `.txt` 列出每次交火、聯手、倒戈的拍數 |
| `spectate.zhlog` | 觀戰程式即時跟著的那一局（整合測試確認觀戰端算出同一個指紋） | 播到最後 |
| `relay.server.txt` | 只斷一條線（A–D），兩人都還在：server 改為轉送，不判離線 | 直接打開這個文字檔（轉送不會留在指令紀錄裡） |
| `resync4.server.txt` | 一台算錯：server 取多數，向正確的一台要世界狀態，交給算錯的那台 | 同上，找 `DESYNC`、`resync` |
| `resync2.server.txt` | 兩人 1:1 平手：server 用自己的指令紀錄重算來裁決 | 找 `no majority` |

## 四、現場示範對帳失敗（約 1 分鐘，可選）

```sh
build/zh-server -n 4 -t 240 --autostart --test-corrupt-bot 2:100 &
build/zh-replay --watch 127.0.0.1:7700
```

第 100 拍時 2 號電腦玩家故意把自己的分數加 0.01，下一次對帳就會出現 `DESYNC`。server 會取多數那一方的世界狀態送給它，之後所有人的指紋又一致，結束時是 `AGREE`。同一個 server 加 `--test-cut-bot 2:80` 可以示範備援轉送。

## 五、分工（11/18 定案；誰講哪一段）

| 人 | 角色 | 主要負責的程式 | 驗收時講 |
|---|---|---|---|
| 黃奕淇 | A：server | `src/server/`：連線 thread 的狀態機（5.10）、計時 thread（self-pipe）、紀錄 thread；開局與互連逾時補位、斷線處理（指令詢問、合併、離線宣告）、重連、備援轉送、對帳裁決、情報卡、觀戰轉送 | server 的三條 thread 與狀態 × 訊息表；斷線與重連的流程 |
| 陳宥廷 | B：client 網路＋電腦玩家 | `src/net/`（訊框、協定）、`src/client/` 的 net／tick thread（lockstep、指令延遲、承諾揭曉）、互連與延遲量測、重連追趕、對帳同步、語音密線；`bot_brain.c` 與 LLM 玩家 | client 的三條 thread；一拍的流程；為什麼不會不同步 |
| 游閔皓 | C：規則引擎＋介面 | `src/core/engine.c`（R1–R7、衝突處理順序 5.13）、城池節點圖地圖與平衡模擬（`zh-sim`、`docs/balance.md`）；`src/ui/` 的 ncurses 與 raylib 介面（節點圖、拖曳派兵）、重播與觀戰畫面 | 5.13 衝突情境怎麼解；迷霧；重播的決定性 |

（如果實際的分工有調整，改這張表就好。）

## 六、對照老師的要求

見 design.md 5.14，以及第十一節的實作對照表。問卷內容我們這邊看不到（課程網頁從雲端連不進去），請對照問卷逐條確認第十一節都有「完成」。

## 七、一定要真人做的事

- 多台電腦的區網實測（第一節）。
- 在 Mac 上跑圖形介面，確認 raylib 版本與字型。
- 語音密線用真的麥克風試一次。
- 用真的 Claude 憑證跑一局 LLM 玩家。
- 依問卷逐條檢查。
- 城池版的數值（開局 6 人、中立守軍 4、產兵間隔、單城上限 20、倒戈曝光時間）是模擬給的建議值，最好真人試玩一兩局再定。
- 秘密任務（R1.6）在 12/09 的城池改版拿掉，淘汰制是組內定案（12/15）；如果問卷列了秘密任務，當場說明這個取捨。
