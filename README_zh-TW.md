# 進階錄影系統(DCS Advanced Recording System, ARS)

DCS World 的自動錄影外掛，當前只能用在F-18C此飛機上，功能包含:HUD錄影，MFDs，TGP，機外攝影機(F-100D那種)，以及最多3台即時GoPro攝影機



## 設計妥協與取捨

沒辦法，從技術本質上而言，要達到即時多台 GoPro 視角就是會吃效能。因為每多一個 GoPro 視角，DCS 就多渲染一個畫面，不吃效能才奇怪。我的電腦(DCS 2.9.33、1080p + DLSS，RTX3060 12GB)上 0 / 1 / 3 個 GoPro 約 80 / 46 / 24 FPS。



## 風險(重要! 請仔細閱讀!)

- 它靠在攔截/修改 DCS 的記憶體運作(引擎的 Lua 載入與 Direct3D 11 繪製)，並讀寫部分引擎內部資料。不會改 DCS 安裝資料夾裡的任何檔案。
- 會在任務開始 20 秒後打開 DCS 自己的「儀表螢幕每幀更新」執行期選項，任務結束時還原(`guncam.ini` 的 `rt_every_frame = 1`，設 0 即關閉)。
- DCS 每次更新都可能讓它失效。
- 尚未測試：反作弊、多人伺服器、強制完整性檢查(IC)的伺服器。
- `-GoPro` 模式絕對會破壞IC。

## 需求

- DCS World **2.9.34.31370**
- Windows 10 / 11(N 版需要 Media Feature Pack)。
- F/A-18C:當前只有他能用

## 安裝

1. 到右邊的 **Releases** 下載最新的 zip(**不要**按綠色的 Code 按鈕下載，那是原始碼，裡面沒有 DLL，裝不起來)。
   關掉 DCS，解壓縮到 DCS 資料夾**以外**的地方。
2. 點擊 `Install.cmd` 。

   要加功能：在該資料夾開終端機，選項接在後面，例如 `Install.cmd -Panel -GoPro`

   | 選項 | 功能 | 機型 |
   |---|---|---|
   | `-Panel` | 設定面板 | 全部 |
   | `-GoPro` | 座艙 GoPro 視角(**會破壞 IC**) | F/A-18C |
   | `-Strike` | 外部武器攝影機 | F/A-18C |

3. **只有裝了 `-GoPro` 才要做**：DCS 選項 > 系統 > 螢幕，選 `Advanced Recording System GoPro`(`x1` = 1 個相機、`x2` = 2 個相機、無注記 = 3 個)，重開 DCS。
   這個版面每次飛行都會多畫 GoPro 畫面(非常吃效能)，不用時記得改回原本的。



### 讓 GoPro 畫面顯示飛行員的頭(選配，需要 Python 3)

`Install.cmd -GoPro` 裝完就能使用，只是 GoPro 畫面裡**沒有飛行員的頭**，想要有頭：

1. 在解壓縮的資料夾開終端機，執行這兩行(`<你的 DCS>` 換成你的 DCS 安裝路徑，例如 `E:\DCS World`)：
   ```
   python -I probe\make_head_shadow.py "<你的 DCS>\Mods\aircraft\FA-18C\Cockpit\Shape\Cockpit_F-18C.EDM"
   python -I probe\make_visor_blank.py "<你的 DCS>\Mods\aircraft\FA-18C\Cockpit\Shape\pilot_F18_visor_sprt.edm"
   ```
2. 再執行一次 `Install.cmd -GoPro`(其他選項照加)。

完整性檢查(IC)：會破壞 IC(紅盾)。

## 使用


**錄影時機**

| 觸發 | 錄多久 |
|---|---|
| 扣板機(第一段) | 扣板機前 3 秒 → 最後一發後 10 秒 |
| 發射飛彈、投彈、拋油箱 | 45 秒(不要：`guncam.ini` 設 `release_seconds = 0`) |
| 手動：LCtrl + LShift + R(DCS 視窗要在最前面) | 再按一次停止，最長 1 小時 |

**存檔位置**

`Saved Games\DCS\GunCam\<任務日期>\`，每次錄影一組檔案：

| 檔名 | 內容 | 需要 |
|---|---|---|
| `GUN-時-分-秒.mp4` | HUD | — |
| 結尾 `-LDDI` `-RDDI` `-AMPCD` | 三個座艙螢幕 | 預設就有 |
| 結尾 `-GP1` ~ `-GP3` | GoPro 視角 | `-GoPro` |
| 結尾 `-EXT1` `-EXT2` | 外部武器攝影機(從武器離架才開始錄) | `-Strike` |

**改設定**

- 設定面板：遊戲內按 Ctrl + Shift + F7(要裝 `-Panel`)。每一項都有寫改了什麼時候生效。
- 不用面板就直接改 `Saved Games\DCS\Scripts\GunCam\guncam.ini`。
- 想在 F/A-18C 以外的機型錄：`aircraft_only = 1` 改成 `0`(未測)。

## 已知限制

VR 未測試，當前只有F-18有這個功能
若 GoPro 頭部規則算不出你的渲染尺寸(log 出現 `head: skipsize auto: cannot derive`)，在 `guncam.ini` 加一行 `skipsize = WxH`(例如 `skipsize = 1280x720`)。

## 回報問題

附上 `Saved Games\DCS\Logs\guncam.log`(先在 `guncam.ini` 設 `diag = 1` )。

## 解除安裝

解除安裝前，請先把 DCS 選項 > 系統 > 螢幕 改回一般版面(Advanced Recording System GoPro 版面檔會被刪掉)。然後執行 `Uninstall.cmd`。

## FOR開發者

- 建置需求：Windows 10 / 11、Visual Studio 2022(或 Build Tools)含「使用 C++ 的桌面開發」工作負載(MSVC 與 Windows SDK 都包含在內)、CMake 3.16 以上。
- 建置：`cmake -S native -B native\build -G "Visual Studio 17 2022" -A x64`，再 `cmake --build native\build --config Release`。DLL 在 `native\build\Release\dcs_guncam.dll`(靜態 CRT，不需要 vcredist)。`Install.cmd` 旁邊沒有 `dcs_guncam.dll` 時就用這個；也可以把它複製到 `Install.cmd` 旁邊。

### 幫其他機型加上這套系統

每個機型一個設定檔，放在 `aircraft\`(現有 `F18.ini`、`F16.ini`；各欄位說明見 `F18.ini` 的註解)。

1. 複製 `F16.ini`，改名成 `<機型id>.ini`(例如 `F15E.ini`)。
2. 改這兩行：
   - `type`：DCS 的機型名稱(例如 `F-16C_50`)，`aircraft_only = 1` 時靠它判斷要不要錄。
   - `device_init`：該機座艙腳本路徑的一段，全小寫、用 `/`(例如 `f-16c/cockpit/scripts/device_init.lua`)。

   `ini = ...` 開頭的行是安裝時寫進 `guncam.ini` 的預設值，照需要調。
3. 看你要做到哪一層：

   | 想要 | 要做什麼 |
   |---|---|
   | 只錄螢幕畫面 | `hud_family = none`、`ini = hud_clone = 0`，不用寫程式 |
   | HUD 錄影 | HUD 跟現有機型同一類：`hud_family = F16` 或 `F18`，不用寫程式。不同類：要在 `probe\gc_*.lua` 加新分支 |
   | GoPro 畫面裡有飛行員的頭 | 要 `mainpanel_init`、`shape`、`head.*` 規則，加上替身座艙模型。`make_head_shadow.py` 目前只認 F/A-18C，其他機型要改腳本 |

4. 測試：`Install.cmd -Aircraft <機型id>`，進遊戲飛一趟，看 `Saved Games\DCS\Logs\guncam.log`。
5. 發 PR 時附上 `diag = 1` 的 `guncam.log` 片段。

## AI 使用揭露與免責聲明

本專案的程式碼是在 AI 協助下寫成的(vibe coding)。所有程式碼都經過作者(一名初級軟體工程師)親自審查，並由數位資深老玩家擔任封閉 alpha 測試員。畫面與行為仍可能跟實際遊戲有出入，歡迎到我們的 Discord 伺服器回報：https://discord.gg/gGY8nNKJUA

與 Eagle Dynamics 無關。作者：Averil0814。

授權：MIT License，見 `LICENSE`。任何人重複使用或修改本程式碼，都必須保留原作者(Averil0814)的版權聲明與授權全文。

<!-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門 -->
