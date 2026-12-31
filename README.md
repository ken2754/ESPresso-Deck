> 日本語版ドキュメントは後半にあります（[日本語セクションへ移動](#espresso-deck-日本語ドキュメント)）。

# ESPresso-Deck

A distraction-free Japanese writer's deck and Markdown reader firmware for the **Waveshare ESP32-S3-ePaper-3.97** (800×480 SSD1677, 16 MB Flash, 8 MB Octal PSRAM).

## Key Features

- **English UI with Full Japanese Writing Support**
  - All menus, dialogs, status bars, banners, and setup portal labels are in English.
  - Real-time romaji-to-hiragana / katakana input (`EN` / `かな` / `カナ`), Japanese font rendering, and kinsoku line-breaking are fully built in.
- **Direct Flash-Mapped Japanese Fonts & 2-Tier Cache**
  - Reads glyph bitmaps directly via `esp_partition_mmap()` from a dedicated 6 MB `fonts` partition.
  - **L1 Cache (32 KB internal SRAM)**: O(1) lookup for ASCII, hiragana, katakana, and Japanese punctuation.
  - **L2 Cache (512 KB PSRAM, 4096 slots)**: Fast cache for kanji across multiple styles (Regular / Bold / Mono / 32 px).
  - Supports dynamic 4-way orientation switching between Landscape (800×480) and Portrait (480×800).
- **BLE HID Keyboard Host (ZMK NKRO / US Layout)**
  - Asynchronous NimBLE HOGP GATT client with bonding persisted in NVS and automatic reconnection on wake.
  - Automatically detects **ZMK NKRO** (15-byte standard and 21-byte extended reports with `LANG1`/`LANG2`) and Boot 6KRO keyboards.
  - Supports manual disconnect for ZMK multi-profile workflows without auto-rescanning.
- **Kana Input Editor**
  - PSRAM-backed UTF-8 gap buffer with 128-step Undo/Redo, range selection (`Ctrl`/`Shift` + arrows, `Ctrl+A`), and clipboard (`Ctrl+X`/`C`/`V`).
  - Visual wrapped-line cursor movement (equivalent to Vim `gj`/`gk`), triple-buffered async partial refresh (no automatic full refresh while typing), and 5-second debounced SD auto-save.
  - Works offline for uninterrupted drafting; converts kana to kanji later via Gemini API.
- **Text & Markdown (`.md`) Reader**
  - Powered by `md4c` (MIT License) supporting CommonMark + GFM: headings (H1–H3), bold, italic, strikethrough, blockquotes, lists, interactive task checkboxes (`☐`/`☑`), dithered code blocks, horizontal rules, and tables.
  - Japanese kinsoku line-breaking, English word wrap, and orphan-heading prevention.
  - Stores reading position (0–1000 permille), font size, and MD/TXT mode in `/sdcard/.meta/bookmarks.json`.
  - Fully usable with the onboard 3-way rotary button alone (including toggling checkboxes).
- **File Manager & Trash**
  - Notes are sorted by last modified time (descending), displaying timestamps and keeping focus on the updated file after editing or renaming.
  - Supports ASCII file/folder renaming, creating folders up to **4 levels deep**, moving documents between folders, deleting empty folders, and full-text search across notes or within the active document.
  - Deleted files move to `/sdcard/.trash` and can be browsed or restored from the menu. Oldest items in Trash are auto-purged only when SD usage exceeds **90%**.
- **On-Demand Wi-Fi & Gemini Kanji Conversion**
  - Stores up to **5 Wi-Fi AP credentials** and connects directly to the strongest visible RSSI AP only when network access is needed, then immediately powers down Wi-Fi RF.
  - Converts either the current paragraph (`Ctrl+Shift+K`) or the entire document (`Ctrl+K`) via Gemini API (default: `gemini-3.8-flash`) while preserving Markdown syntax and English/numeric text.
  - Saves a safety backup to `/sdcard/.history/*.bak` before modifying text and offers instant Accept (`Enter`) or Revert (`Esc` / `Ctrl+Z`).
- **Google Drive 3-Way Bidirectional Sync**
  - Uses OAuth 2.0 Refresh Token (`token.json`) with configurable Drive folder (Folder ID, URL, or folder name; auto-creates if missing) and recursive sync up to 4 folder levels.
  - Baseline state (`/sdcard/.sync/state.json`) + MD5 3-way merge: simultaneous edits are preserved as `*.conflict-YYYYMMDD-HHMM.md` and uploaded to Drive; remote deletes are backed up locally and local deletes move Drive files to Trash.
- **Google Calendar & Tasks Integration (`TODAY.md`)**
  - Special read-only document `TODAY.md` pinned at the top of the root Notes list: **Tasks (`## Tasks`) first**, horizontal rule, then **Calendar (`## Calendar`)**.
  - Supports ESPresso-compatible GTD rules: colon/fullwidth-colon tags, sequential numbered tags (showing only the lowest pending step per tag/list), hides future-dated tasks, shows today's completed tasks, up to 100 tasks and 50 events.
  - Offline checkbox toggles are saved in `/sdcard/.meta/today_state.json` and pushed to Google Tasks on sync.
  - Syncing from `TODAY.md` syncs Calendar/Tasks only; syncing from Notes performs a single-session full sync (Drive + Calendar/Tasks).
- **`#TODO` One-Way Push to Google Tasks**
  - In any regular note containing `- `, `- [ ] `, or `- [x] ` lines directly under `#TODO` / `# TODO` / `## TODO` headings, the menu displays **Send #TODO to Tasks**.
  - Due date tokens (`@yyyymmdd_hhmm`, `@yyyy-mm-dd_hh:mm`, `@yyyymmdd`, `@mmdd`, `@hh:mm`, `@hhmm`, etc.) are automatically split into Google Tasks API `due` (date) and a `[HH:MM] ` title prefix (time).
  - Creates a `.history/` backup before pushing, removes only lines that returned HTTP 200 OK, and refreshes `TODAY.md` in the same Wi-Fi session.
- **Daily 03:00 AM Auto Full Sync & Deep Sleep**
  - Putting the device to sleep saves edits, switches active documents to Reader mode, and arms a daily **03:00 AM** (local timezone) wake timer alongside the `BOOT` button wake source.
  - Sleeping from Notes displays a status splash screen (document count, last modified time, last synced time, battery).
  - At 03:00 AM during sleep, the device wakes headlessly to run a full sync (Drive + Calendar/Tasks), refreshes the e-paper **only if `TODAY.md` was displayed**, and immediately returns to deep sleep. If awake at 03:00 AM, it performs the full sync in place.

## Controls & Shortcuts

### Editor (BLE Keyboard)
| Key | Action |
|---|---|
| `Ctrl+Space` / `CapsLock` | Cycle input mode (`EN ↔ かな ↔ カナ`) |
| `LANG1` / `LANG2` | `LANG1`: `かな` (toggles to `カナ` if already in `かな`) / `LANG2`: `EN` |
| `↑` `↓` / `PageUp` `PageDown` / Rotary `UP`/`DOWN` | Move by visual wrapped line (`gj`/`gk`) |
| `(Ctrl or Shift)` + Arrows / `Home` / `End` | Extend selection (`Esc` clears selection) |
| `Ctrl+A` / `Ctrl+Z` / `Ctrl+Y` | Select All / Undo / Redo (or revert after Gemini convert) |
| `Ctrl+X` / `Ctrl+C` / `Ctrl+V` | Cut / Copy / Paste (PSRAM clipboard) |
| `Ctrl+F` / `F3` / `Shift+F3` | Find in document / Next / Previous match |
| `Ctrl+S` / `Ctrl+N` / `Ctrl+O` (`Esc`) | Save / New Note / Notes list |
| `Ctrl+M` | Switch to Reader view |
| `Ctrl+K` / `Ctrl+Shift+K` | Gemini convert menu (Paragraph / All) / Convert paragraph |
| `Ctrl+G` | Sync Google Drive |
| `Ctrl+Shift+W` (or hold Rotary `UP` on boot) | Open SoftAP Setup Portal (`ESPresso-Deck-Setup`) |
| `Ctrl+1` / `Ctrl+2` / `Ctrl+3` | Font size (16 px / 20 px / 24 px) |
| `Ctrl+R` / `Ctrl+L` | Rotate (Landscape ↔ Portrait) / Full Refresh |
| `BOOT` tap / hold | Context menu (close modal if open) / Full Refresh |
| `Ctrl+B` / `Ctrl+Shift+B` | Scan BLE keyboard / Clear bonds & rescan |

### Notes List
| Input | Action |
|---|---|
| `↑` `↓` `k` `j` / Rotary `UP`/`DOWN` | Move cursor |
| `Enter` / Rotary `PUSH` | New Note / Open `TODAY.md` / Enter folder / Open note |
| `r` | Open note in Reader view |
| `/` / `Ctrl+F` | Search all notes (filename and content) |
| `BS` / `←` / `h` | Parent folder (or exit Trash) |
| `→` / `l` | Enter selected folder |
| `n` / `F2` | Rename file or folder (ASCII) |
| `m` | Move document to another folder |
| `f` | Create new folder (up to 4 levels deep, ASCII) |
| `d` | Delete selected empty folder |
| `g` (`Ctrl+G`) / Rotary `UP` hold | Full sync (Google Drive + Calendar/Tasks) |
| `Ctrl+R` / `Ctrl+L` | Rotate display / Full Refresh |
| `BOOT` tap / hold | Context menu (Trash, Restore, Send/Sync, Disconnect BLE, etc.) / Full Refresh |
| Rotary `PUSH` hold | Disconnect BLE keyboard when connected (no auto-rescan) / Start scan when disconnected |
| `Esc` | Return to active document |

### Text / Markdown Reader
| Input | Action |
|---|---|
| `↓` `j` / Rotary `DOWN` | Next checkbox on page (next page at end), or next page |
| `↑` `k` / Rotary `UP` | Previous checkbox (deselects at top), or previous page |
| `→` `PageDown` / `←` `PageUp` `BS` | Next / Previous page directly |
| Rotary `PUSH` / `Enter` / `Space` / `x` | Toggle focused checkbox (`[ ] ↔ [x]`) and save; otherwise return to Notes |
| `/` (`Ctrl+F`) / `n` (`F3`) / `N` (`Shift+F3`) | Find in document / Next / Previous matching page |
| `m` / Rotary `DOWN` hold | Toggle Markdown / Plain text view |
| `1` `2` `3` / Rotary `UP` hold | Cycle font size (16 / 20 / 24 px) |
| `r` (`Ctrl+R`) / Rotary `PUSH` hold | Rotate display |
| `Ctrl+K` / Menu `Gemini Kanji Convert (All)` | Convert entire document (regular notes only) |
| Menu `Send #TODO to Tasks` | Shown only when regular note contains `#TODO` list items |
| `Ctrl+G` | Sync (`TODAY.md`: Calendar/Tasks only; regular note: Google Drive) |
| `e` (`Ctrl+M`) | Switch to Editor (BLE connected & regular notes only) |
| `BOOT` tap / hold | Context menu / Full Refresh |
| `Esc` (`Ctrl+O`) | Clear checkbox focus, or save bookmark and return to Notes |

> **Without a BLE keyboard**: Keyboard-only actions (New Note, Editor, Rename, New Folder, Search) are hidden automatically. All reading, `TODAY.md` checkbox toggles, `#TODO` push, Trash operations, empty-folder deletion, sync, rotation, and BLE scanning remain available via the rotary button and `BOOT` menu. When BLE is connected, the menu shows **Disconnect BLE Keyboard** (saving and switching to Reader if currently editing).

## Quick Start

### 1. Generate the Japanese Font Pack

`main/jp_fonts.bin` is not bundled in this repository. Generate it locally before flashing (requires Pillow and Noto Sans CJK JP; missing symbols such as `☐`, `☑`, `✔`, `≒` are automatically filled via system fallback fonts or built-in 1bpp synthesis):

```bash
pip install -r tools/requirements.txt
python3 tools/gen_jp_fonts.py
```

### 2. Generate Google OAuth Token (Optional)

1. Enable **Google Drive API**, **Google Calendar API**, and **Google Tasks API** in Google Cloud Console and place your Desktop OAuth client `credentials.json` in the project directory (gitignored).
2. Generate `token.json`:
   ```bash
   python3 tools/generate_token.py
   ```
3. Boot while holding **Rotary `UP`** (or press `Ctrl+Shift+W` / select **Setup Portal** in the menu), connect to Wi-Fi **`ESPresso-Deck-Setup`**, and open `http://192.168.4.1` to configure up to 5 Wi-Fi APs, Gemini API key/model, Google Drive folder (ID/URL/name), optional Task List / Calendar names, timezone, sleep timeout, and `token.json`.

### 3. Build & Flash (ESP-IDF v5.x)

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

When `main/jp_fonts.bin` is present, `idf.py flash` automatically writes it to the `fonts` partition (`0x320000`, 6 MB).

## Security & Publishing Notes

Credentials (`credentials.json`, `token.json`, `.env`, API keys) and generated binaries (`main/jp_fonts.bin`) are excluded via `.gitignore`. All runtime secrets are stored exclusively in device NVS via the SoftAP Setup Portal.

## License

Released under the **MIT License** (see [LICENSE](LICENSE)).

- Bundled third-party library: [md4c](components/md4c/LICENSE.md) (MIT License)
- Font data (`main/jp_fonts.bin`) is not redistributed. Users generate it locally with `tools/gen_jp_fonts.py` (defaults to Noto Sans CJK JP under SIL OFL-1.1).

---

# ESPresso-Deck 日本語ドキュメント

Waveshare **ESP32-S3-ePaper-3.97**（800×480 SSD1677 / 16MB Flash / 8MB Octal PSRAM）向けの、日本語 Writer's Deck & Markdown リーダーファームウェアです。

## 主な特徴

- **英語 UI ＋ 日本語入力・表示機能**
  - メニュー・ダイアログ・ステータスバー・通知・設定ポータルなど全 UI 表示を英語に統一しています。
  - リアルタイムのローマ字→ひらがな／カタカナ入力（`EN` / `かな` / `カナ`）、日本語フォント描画、禁則処理、Gemini API 漢字変換などの日本語機能はそのまま搭載しています。
- **Flash ダイレクト読み出し＆2層キャッシュ日本語フォントエンジン**
  - 6MB 専用 `fonts` パーティションから `esp_partition_mmap()` でグリフビットマップを直接参照します。
  - **L1 キャッシュ（内部 SRAM 32KB）**: ASCII・ひらがな・カタカナ・和文句読点を O(1) で高速参照。
  - **L2 キャッシュ（PSRAM 512KB / 4096 slots）**: 漢字および複数書体（Regular / Bold / Mono / 32px）をキャッシュ。
  - 横 (800×480) / 縦 (480×800) の 4 方向動的回転に対応。
- **BLE HID キーボードホスト（ZMK NKRO / US 配列）**
  - 非同期 NimBLE HOGP GATT クライアントによりペアリング情報を NVS へ永続化し、スリープ復帰時に自動再接続します。
  - **ZMK NKRO**（標準 15B / 拡張 21B `LANG1`/`LANG2`）および Boot 6KRO を自動判別します。
  - ZMK の別プロファイル操作向けに、自動再スキャンを抑止する手動切断に対応しています。
- **かな入力エディタ**
  - PSRAM 上の UTF-8 対応 Gap Buffer（128 ステップ Undo/Redo）、範囲選択（`Ctrl`/`Shift` + 矢印、`Ctrl+A`）、クリップボード（`Ctrl+X`/`C`/`V`）を搭載。
  - 折り返し対応の**見た目の行単位カーソル移動**（Vim の `gj`/`gk` 相当）、3 バッファ非同期 Partial Refresh（入力中の自動全体再描画なし）、5 秒デバウンス SD 自動保存に対応。
- **テキスト / Markdown (`.md`) リーダー**
  - `md4c`（MIT License）により CommonMark + GFM（見出し H1〜H3、太字、斜体、取り消し線、引用、箇条書き・チェックボックス `☐`/`☑`、25% 網掛けコードブロック、水平線、テーブル）を描画します。
  - 日本語禁則処理・英文ワードラップ・見出し孤立防止ページネーションに対応。
  - 読書位置（パーミル 0〜1000）・フォントサイズ・MD/TXT 切替を `/sdcard/.meta/bookmarks.json` に保存します。
  - キーボード未接続時も本体 3 方向ロータリーボタンだけで閲覧およびチェックボックス操作が可能です。
- **ファイル管理 & ゴミ箱**
  - 最終更新日時の降順ソート固定・更新日時表示に対応し、編集・リネーム後は対象ファイルへ自動フォーカスします。
  - 英数リネーム、**最大 4 階層**のフォルダ作成／改名／移動／空フォルダ削除、全ノート横断検索・ドキュメント内検索に対応。
  - ファイル削除は `/sdcard/.trash` へ移動し、メニューから閲覧・復元可能です。SD カード使用量が **90% を超えた時のみ**、古い順に自動削除されます。
- **オンデマンド Wi-Fi & Gemini 漢字変換**
  - **最大 5 つの Wi-Fi AP** を登録でき、通信時のみ周辺 AP をスキャンして最も電波強度（RSSI）が高い AP へ直接接続し、完了後に即 RF を停止します。
  - カーソル段落変換（`Ctrl+Shift+K`）および全文変換（`Ctrl+K`）に対応（デフォルト: `gemini-3.8-flash`）。Markdown 記法・英数字を保持したまま変換し、変換前に `/sdcard/.history/*.bak` へ自動バックアップした上で確定（`Enter`）／取消（`Esc` / `Ctrl+Z`）を選べます。
- **Google Drive 3-Way 双方向同期**
  - OAuth 2.0 Refresh Token 方式（`token.json`）を採用。フォルダ ID / URL / フォルダ名で同期先を指定でき（未作成時は自動作成）、最大 4 階層を再帰同期します。
  - `/sdcard/.sync/state.json` と MD5 による 3-Way 同期で、双方変更時は `*.conflict-YYYYMMDD-HHMM.md` に退避してデータ消失を防ぎます。
- **Google Calendar & Tasks 統合（`TODAY.md`）**
  - ルート一覧先頭に固定表示される読み取り専用文書 **`TODAY.md`** に、上段 **`## Tasks`**・区切り線・下段 **`## Calendar`** の順で最大 100 タスク＋50 予定を表示します。
  - コロン／全角コロンタグ、末尾数字シーケンシャルタグの最小番号フィルタ、未来日非表示、当日完了表示、GTD 優先順ソートに対応。
  - オフラインでのチェック切替は `/sdcard/.meta/today_state.json` に記録され、次回同期時に Google Tasks API へ自動反映されます。
  - `TODAY.md` 閲覧中は Calendar/Tasks のみ高速同期、ノート一覧からは Google Drive ＋ Calendar/Tasks の全同期を 1 回の接続で実行します。
- **`#TODO` → Google Tasks 一方向送信**
  - 通常ノートの `#TODO` / `# TODO` / `## TODO` 見出し直下に `- ` / `- [ ] ` / `- [x] ` 行がある場合のみ、メニューに **Send #TODO to Tasks** を表示します。
  - 期限トークン（`@yyyymmdd_hhmm`, `@yyyy-mm-dd_hh:mm`, `@yyyymmdd`, `@mmdd`, `@hh:mm`, `@hhmm` 等）は Google Tasks API の `due`（日付）と `[HH:MM] ` プレフィックス（時刻）へ自動分離して登録されます。
  - 送信前に `.history/` へバックアップを作成し、成功（HTTP 200 OK）した行のみ文書から削除し、同一 Wi-Fi セッションで `TODAY.md` も更新します。
- **毎日 03:00 AM 自動全同期 & スリープ運用**
  - スリープ時は自動保存してリーダー表示へ切替え、`BOOT` ボタン復帰と併せて毎日 **03:00 AM**（ローカル時刻）のタイマー復帰を設定します。
  - ノート一覧からスリープすると、ドキュメント数・最終更新日時・最終同期日時・バッテリーを表示するスプラッシュ画面を描画します。
  - 03:00 AM のスリープ復帰時は画面・BLE を立ち上げずに全同期（Drive + Calendar/Tasks）を実行し、**スリープ前の表示が `TODAY.md` だった場合のみ再描画**して即ディープスリープへ戻ります。起動中に 03:00 AM を迎えた場合はその場で全同期のみを実行します。

## 操作ショートカット

### エディタ（BLE キーボード）
| キー | 動作 |
|---|---|
| `Ctrl+Space` / `CapsLock` | 入力モード切替（`EN ↔ かな ↔ カナ`） |
| `LANG1` / `LANG2` | `LANG1`: `かな`（`かな`中は`カナ`へトグル） / `LANG2`: `EN` |
| `↑` `↓` / `PageUp` `PageDown` / ロータリー `UP`/`DOWN` | 見た目の折り返し行単位の移動（`gj`/`gk`） |
| `(Ctrl または Shift)` + 矢印 / `Home` / `End` | 範囲選択（`Esc` で解除） |
| `Ctrl+A` / `Ctrl+Z` / `Ctrl+Y` | 全選択 / Undo / Redo（変換確認中はロールバック） |
| `Ctrl+X` / `Ctrl+C` / `Ctrl+V` | カット / コピー / ペースト（PSRAM クリップボード） |
| `Ctrl+F` / `F3` / `Shift+F3` | ドキュメント内検索 / 次の一致 / 前の一致 |
| `Ctrl+S` / `Ctrl+N` / `Ctrl+O` (`Esc`) | 保存 / 新規ノート / ノート一覧 |
| `Ctrl+M` | リーダー表示へ切替 |
| `Ctrl+K` / `Ctrl+Shift+K` | Gemini 変換メニュー（段落／全文） / カーソル段落変換 |
| `Ctrl+G` | Google Drive 同期 |
| `Ctrl+Shift+W`（または起動時ロータリー `UP` 長押し） | SoftAP 設定ポータル起動（`ESPresso-Deck-Setup`） |
| `Ctrl+1` / `Ctrl+2` / `Ctrl+3` | フォントサイズ切替（16 / 20 / 24 px） |
| `Ctrl+R` / `Ctrl+L` | 画面回転（横 ↔ 縦） / フルリフレッシュ |
| `BOOT` 短押し / 長押し | コンテキストメニュー（モーダル中は閉じる） / フルリフレッシュ |
| `Ctrl+B` / `Ctrl+Shift+B` | BLE スキャン / ボンド消去＆再スキャン |

### ノート一覧
| 操作 | 動作 |
|---|---|
| `↑` `↓` `k` `j` / ロータリー `UP`/`DOWN` | カーソル移動 |
| `Enter` / ロータリー `PUSH` | 新規ノート / `TODAY.md` / フォルダ移動 / ノートを開く |
| `r` | リーダー表示で開く |
| `/` / `Ctrl+F` | 全ノート横断検索（ファイル名・本文） |
| `BS` / `←` / `h` | 上のフォルダへ（ゴミ箱表示中は一覧へ戻る） |
| `→` / `l` | フォルダを開く |
| `n` / `F2` | ファイル名・フォルダ名変更（英数） |
| `m` | フォルダ移動 |
| `f` | 新規フォルダ作成（最大 4 階層・英数） |
| `d` | 空フォルダ削除 |
| `g` (`Ctrl+G`) / ロータリー `UP` 長押し | 全同期（Google Drive + Calendar/Tasks） |
| `Ctrl+R` / `Ctrl+L` | 画面回転 / フルリフレッシュ |
| `BOOT` 短押し / 長押し | コンテキストメニュー（ゴミ箱・復元・同期・BLE 切断 等） / フルリフレッシュ |
| ロータリー `PUSH` 長押し | BLE 接続中は手動切断（自動再スキャンなし） / 未接続時はスキャン開始 |
| `Esc` | 直前のドキュメントへ戻る |

### テキスト / Markdown リーダー
| 操作 | 動作 |
|---|---|
| `↓` `j` / ロータリー `DOWN` | ページ内の次のチェックボックスへ移動（末尾で次ページ）、なければ次ページ |
| `↑` `k` / ロータリー `UP` | 前のチェックボックスへ移動（先頭で解除）、なければ前ページ |
| `→` `PageDown` / `←` `PageUp` `BS` | ページ単位で次／前へ移動 |
| ロータリー `PUSH` / `Enter` / `Space` / `x` | 選択中チェックボックスを `[ ] ↔ [x]` 切替＆保存／未選択時は一覧へ |
| `/` (`Ctrl+F`) / `n` (`F3`) / `N` (`Shift+F3`) | ドキュメント内検索 / 次・前の一致ページ |
| `m` / ロータリー `DOWN` 長押し | Markdown / プレーンテキスト切替 |
| `1` `2` `3` / ロータリー `UP` 長押し | フォントサイズ切替（16 / 20 / 24 px） |
| `r` (`Ctrl+R`) / ロータリー `PUSH` 長押し | 画面回転 |
| `Ctrl+K` / メニュー `Gemini Kanji Convert (All)` | 文書全体の Gemini 漢字変換（通常ノートのみ） |
| メニュー `Send #TODO to Tasks` | 通常ノートに `#TODO` 対象行がある時のみ表示 |
| `Ctrl+G` | 同期（`TODAY.md`: Calendar/Tasks のみ / 通常ノート: Google Drive） |
| `e` (`Ctrl+M`) | エディタへ戻る（BLE 接続中かつ通常ノートのみ） |
| `BOOT` 短押し / 長押し | コンテキストメニュー / フルリフレッシュ |
| `Esc` (`Ctrl+O`) | チェック選択解除、またはしおり保存して一覧へ |

> **BLE キーボード未接続時**: キーボード必須の操作（新規ノート・編集・リネーム・新規フォルダ・検索）は自動で非表示になります。閲覧・`TODAY.md` チェック操作・`#TODO` 送信・ゴミ箱操作・空フォルダ削除・同期・回転・BLE スキャンはロータリーボタンと `BOOT` メニューのみで完結します。BLE 接続中のメニューには **Disconnect BLE Keyboard** が表示され、編集中に実行すると保存してリーダーへ切り替わります。

## クイックスタート

### 1. 日本語フォントパック生成

`main/jp_fonts.bin` はリポジトリに含めていません。ビルド前に生成してください（Pillow + Noto Sans CJK JP が必要です。`☐` / `☑` / `✔` / `≒` 等の欠損記号はフォールバックフォントまたは内蔵 1bpp 合成で自動補完されます）：

```bash
pip install -r tools/requirements.txt
python3 tools/gen_jp_fonts.py
```

### 2. Google OAuth トークン生成（任意）

1. Google Cloud Console で **Google Drive API**・**Google Calendar API**・**Google Tasks API** を有効化し、デスクトップアプリ用 OAuth の `credentials.json` を配置します（`.gitignore` 対象）。
2. `token.json` を生成します：
   ```bash
   python3 tools/generate_token.py
   ```
3. ロータリー `UP` を押しながら起動（または `Ctrl+Shift+W` / メニューの **Setup Portal**）し、Wi-Fi **`ESPresso-Deck-Setup`** に接続して `http://192.168.4.1` を開きます。最大 5 つの Wi-Fi AP、Gemini API キー／モデル、Google Drive フォルダ（ID / URL / フォルダ名）、任意のタスクリスト／カレンダー名、タイムゾーン、スリープ時間、`token.json` を設定できます。

### 3. ビルド & フラッシュ（ESP-IDF v5.x）

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

`main/jp_fonts.bin` が存在する場合、`idf.py flash` 時に `fonts` パーティション（`0x320000`, 6MB）へ自動で書き込まれます。

## セキュリティ

認証情報（`credentials.json`, `token.json`, `.env`, API キー等）および生成物（`main/jp_fonts.bin`）は `.gitignore` で除外しています。実行時の設定値は SoftAP 設定ポータル経由で端末の NVS にのみ保存されます。

## ライセンス

本プロジェクトは **MIT License** で公開しています（詳細は [LICENSE](LICENSE)）。

- 同梱外部ライブラリ: [md4c](components/md4c/LICENSE.md)（MIT License）
- フォントデータ（`main/jp_fonts.bin`）は再配布しません。各自の環境で `tools/gen_jp_fonts.py` を用いて生成してください（標準設定では SIL OFL-1.1 の Noto Sans CJK JP を参照します）。
