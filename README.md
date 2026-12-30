# ESPresso-Deck

Waveshare **ESP32-S3-ePaper-3.97**（800×480 SSD1677 / 16MB Flash / 8MB Octal PSRAM）向けの日本語 Writer's Deck & Markdown リーダーファームウェアです。

## 主な特徴（計画・実装状況）

- **Phase 1（完了）: ハードウェア基盤 & 2層キャッシュ日本語フォントエンジン**
  - ESP-IDF v5.x ベース（`ken2754/ESPresso` の BSP・AXP2101 PMIC・PCF85063 RTC・SDSPI 設計を継承）
  - 6MB 専用 `fonts` パーティションからの `esp_partition_mmap()` ダイレクト読み出し
  - **L1 キャッシュ（内部 SRAM 32KB）**: ASCII + ひらがな + カタカナ + 和文句読点の O(1) 直参照
  - **L2 キャッシュ（PSRAM 512KB / 4096 slots）**: 漢字および複数書体（Regular / Bold / Mono / 32px）の高速キャッシュ
  - 横 (800×480) / 縦 (480×800) 4方向動的回転 & 1bpp ハーフトーン網掛け描画
- **Phase 2（完了）: BLE HID Host (ZMK NKRO + US 配列) & かな入力エディタ**
  - Direct 非同期 NimBLE HOGP GATT クライアントによる ZMK ペアリング・NVS ボンド永続化・自動再接続（Report Map パーサで NKRO/Boot キーボード ID を自動判別）
  - **ZMK NKRO**（標準 15 バイト / 拡張 21 バイト `LANG1`/`LANG2`）および Boot 6KRO 自動判別、US 配列対応
  - **英数 (`EN`) / ひらがな (`かな`) / カタカナ (`カナ`)** リアルタイムローマ字変換エンジン（促音・撥音 `nn`/`n'`・和文句読点・Markdown 記号パススルー対応）
  - PSRAM 上の UTF-8 対応 **Gap Buffer + Undo/Redo (128 ステップ)**、範囲選択 (`Ctrl`/`Shift` + カーソル移動、`Ctrl+A`) & クリップボード (`Ctrl+X`/`C`/`V`)、折り返し対応の**見た目の行単位カーソル上下移動**（Vim の `gj`/`gk` 相当）、3 バッファ非同期 Partial Refresh（編集中は自動全体再描画なし・書き出しのリズム優先、必要時のみ `BOOT` 長押し／`Ctrl+L` で手動フルリフレッシュ）、SD 自動保存（5 秒デバウンス）
  - ロータリーボタン & キーボード両対応のノート一覧・ファイル管理 UI（最終更新日時表示・降順ソート固定、編集・リネーム後の先頭自動フォーカス、英数リネーム、最大 4 階層のフォルダ作成／改名／移動／空フォルダ削除、サブメニュー経由のファイル削除＆`.trash` ゴミ箱と SD 使用量 90% 超過時の古い順自動削除、全ノート横断検索・ドキュメント内検索）
  - 縦横全画面共通で BLE・バッテリー状態をタイトル行右上に配置（縦画面では自動省略表示）
- **Phase 3（完了）: テキストリーダー & Markdown (`.md`) レンダリング (`md4c`)**
  - MIT ライセンスの C99 パーサ `md4c`（CommonMark + GFM: 見出し H1〜H3、太字、斜体、取り消し線、引用、箇条書き・タスクリスト `☐`/`☑`、25% 網掛けコードブロック、水平線、テーブル）を組み込み
  - **日本語禁則処理**（行頭禁則・行末禁則）＋ 英文ワードラップ ＋ 見出し孤立防止ページネーション
  - `/sdcard/.meta/bookmarks.json` によるパーミル（0〜1000）読書位置保存（縦横回転・フォントサイズ変更しても同じ位置を復元）
  - キーボード未接続時は **本体 3 方向ロータリーボタン単体** で電子書籍リーダー＋タスクリストのチェック切替まで完結
- **Phase 4（完了）: オンデマンド Wi-Fi（5 AP 最強 RSSI 自動選択）& Gemini API 漢字変換**
  - SoftAP 設定ポータル（`ESPresso-Deck-Setup` / `http://192.168.4.1`）で **最大 5 つの Wi-Fi AP**・Gemini API キー・モデル（デフォルト **`gemini-3.8-flash`**、`gemini-helium` 切替可）・Google OAuth `token.json`・Google Drive フォルダ設定を NVS に保存（ロータリー `UP` を押しながら起動、または `Ctrl+Shift+W`）
  - 通常執筆・閲覧時は Wi-Fi RF を完全停止し、通信時のみ周辺 AP を高速スキャン → 登録済み（最大 5 件）の中で **最も電波強度（RSSI）が高い AP のチャンネル／BSSID へ直接接続** → SNTP 時刻合わせ → 完了後に即切断
  - カーソル段落変換 (`Ctrl+Shift+K`) および文書全体の段落・見出し境界チャンク変換 (`Ctrl+K`)、Markdown 記法保持プロンプト、変換前の `/sdcard/.history/*.bak` 自動バックアップ、変換直後の確定 (`Enter`) / ロールバック (`Esc` / `Ctrl+Z`) 確認 UI
- **Phase 5（完了）: Google Drive 3-Way 双方向同期・Google Calendar & Tasks (`TODAY.md`) 統合・スリープ運用**
  - `ESPresso` 踏襲の Refresh Token 方式（[tools/generate_token.py](tools/generate_token.py) で `drive` / `calendar` / `tasks` スコープの `token.json` を生成し Web ポータルから登録）
  - 任意の Google Drive フォルダを **フォルダ ID / フォルダ URL / フォルダ名** のいずれでも指定可能（フォルダ名指定で未作成なら自動作成、最大 4 階層のサブディレクトリ再帰同期対応）
  - `/sdcard/.sync/state.json` ベースライン＋RFC 1321 MD5 による **3-Way 双方向同期**：双方変更時はローカル版を `*.conflict-YYYYMMDD-HHMM.md` に退避して Drive にもアップロードしデータ消失を防止、削除時は Drive 側をゴミ箱移動（`trashed=true`）・ローカル側は `.history/` にバックアップ
  - **特殊文書 `TODAY.md`（Google Calendar & Tasks 統合）**：ルートのノート一覧先頭に固定表示され、上部に Google Tasks（`ESPresso` 継承のコロン／全角コロンタグ・末尾数字シーケンシャルタグ最小番号フィルタ・未来日非表示・当日完了表示・GTD 優先順ソート・最大 100 タスク）、区切り線の下に当日のカレンダー予定（時刻昇順＋終日予定・最大 50 件）を 1 文書としてリーダー閲覧可能。オフラインでチェックボックスを ON/OFF した変更は `/sdcard/.meta/today_state.json` に記録され、同期時に Google Tasks API へ自動反映
  - **任意ノートからの `#TODO` → Google Tasks 一方向送信**：通常ノート内の `#TODO`（`# TODO` / `## TODO`）直下の `- ` / `- [ ] ` / `- [x] ` 行を検出した時のみサブメニューに「TODO を GoogleTasks に送信」を表示。`@yyyymmdd_hhmm` や `@yyyy-mm-dd_hh:mm`・`@yyyymmdd`・`@mmdd`・`@hh:mm` 等の期限指定を Google Tasks API の `due`（日付）＋ `[HH:MM] ` プレフィックス（時刻）へ自動分離して登録し、`.history/` バックアップ後に送信成功した行だけを削除して `TODAY.md` も同時更新
  - **`TODAY.md` 閲覧中の同期 (`Ctrl+G` / サブメニュー)** は Calendar/Tasks のみ高速同期、**ノート一覧からの同期 (`g` / ロータリー `UP` 長押し / サブメニュー)** は Google Drive ＋ Calendar/Tasks を 1 回のオンデマンド Wi-Fi 接続で一括同期→即切断
  - **毎日 03:00 AM 自動全同期**：スリープ中は 03:00 AM にタイマー復帰して Google Drive ＋ Calendar/Tasks 全同期を行い、`TODAY.md` が表示されている場合のみ画面を再描画して即スリープへ戻る（他画面・スプラッシュ表示中は画面非更新で省電力化）。03:00 AM に起動していた場合はそのまま全同期のみを実施
  - スリープ遷移時はドキュメントを自動保存してリーダー表示へ切替え、メニューからのスリープ時はドキュメント件数・最終更新日時・最終同期日時を表示するスプラッシュ画面を描画（復帰時は直前の画面を復元＋BLE 自動スキャン）

## 操作ショートカット（US 配列 & ロータリーボタン）

### エディタ
| キー | 動作 |
|---|---|
| `Ctrl+Space` / `CapsLock` | 入力モード切替 (`EN ↔ かな ↔ カナ`) |
| `LANG1` / `LANG2` | `LANG1`: `かな`（`かな`中は`カナ`へトグル） / `LANG2`: `EN`（ZMK 拡張 NKRO 対応） |
| `↑` `↓` / `PageUp` `PageDown` / ロータリー `UP` `DOWN` | **見た目の折り返し行単位**での上下移動（Vim の `gj`/`gk` 相当） |
| `(Ctrl または Shift)` + 矢印 / `Home` / `End` / `PageUp` / `PageDown` | 範囲選択（黒反転表示、`Esc` で選択解除） |
| `Ctrl+A` | ドキュメント全選択 |
| `Ctrl+Z` / `Ctrl+Y` | Undo / Redo（変換直後の確認時はロールバック） |
| `Ctrl+X` / `Ctrl+C` / `Ctrl+V` | 選択範囲をカット / コピー / ペースト（PSRAM クリップボード） |
| `Ctrl+F` / `F3` (`Ctrl+Shift+F`) / `Shift+F3` | ドキュメント内検索 / 次の一致 / 前の一致（EN・かな・カナ入力対応） |
| `Ctrl+S` / `Ctrl+N` / `Ctrl+O` (`Esc`) | 手動保存 / 新規ノート作成 / ノート一覧 |
| `Ctrl+M` | Markdown / テキストリーダー表示へ切替 |
| `Ctrl+K` / `Ctrl+Shift+K` | Gemini 漢字変換メニュー（段落／全文） / カーソル段落の即変換 |
| `Ctrl+G` | Google Drive 双方向同期（オンデマンド Wi-Fi） |
| `Ctrl+Shift+W`（または起動時ロータリー `UP`） | SoftAP 設定ポータル起動 (`ESPresso-Deck-Setup`) |
| `Ctrl+1` / `Ctrl+2` / `Ctrl+3` | フォントサイズ切替 (16px / 20px / 24px + SRAM L1 更新) |
| `Ctrl+R` / `Ctrl+L` | 画面回転 (横 800×480 ↔ 縦 480×800) / 手動 Full Refresh |
| `BOOT` 短押し / 長押し | **コンテキストサブメニュー表示**（`#TODO` 送信・BLE 切断時は保存してリーダー遷移・モーダル中は閉じる） / **手動 Full Refresh** |
| `Ctrl+B` / `Ctrl+Shift+B` | BLE スキャン開始 / ボンド全消去＆再スキャン |

### ノート一覧（最終更新日時の降順ソート固定・最大 4 階層）
| 操作（キーボード / ロータリー） | 動作 |
|---|---|
| `↑` `↓` `k` `j` / ロータリー `UP` `DOWN` | カーソル移動（編集・リネーム後は対象ドキュメントへ自動追従） |
| `Enter` / ロータリー `PUSH` | 新規ノート作成 / `TODAY.md` を開く / フォルダへ移動 / ドキュメントを開く |
| `r` | ドキュメントをリーダー表示で開く |
| `/` / `Ctrl+F` | **全ノート横断検索**（ファイル名・本文、EN・かな・カナ入力対応） |
| `BS` / `←` / `h` | 上のフォルダへ戻る（ゴミ箱表示中はノート一覧へ戻る） |
| `→` / `l` | 選択中フォルダへ入る |
| `n` / `F2` | 文書名・フォルダ名のリネーム（英数字・`-`・`_`・`.`） |
| `m` | 選択中ドキュメントのフォルダ移動先を選択 |
| `f` | 新規フォルダ作成（最大 4 階層まで・英数のみ） |
| `d` | 選択中フォルダの削除（**中身が空の場合のみ有効**） |
| サブメニュー「ゴミ箱へ移動」 / 「ゴミ箱を開く」 | ドキュメントを `/sdcard/.trash` へ移動 / ゴミ箱から閲覧・復元（SD 使用量が **90% 超** の時のみ、90% 以下になるまで最終更新日時の古い順に自動削除） |
| `g` (`Ctrl+G`) / ロータリー `UP` 長押し | **全同期（Google Drive ＋ Calendar/Tasks）** |
| `Ctrl+R` / `Ctrl+L` | 横↔縦回転 / Full Refresh |
| `BOOT` 短押し / 長押し | **コンテキストサブメニュー表示**（モーダル表示中は閉じる） / **手動 Full Refresh** |
| ロータリー `PUSH` 長押し | **BLE 接続中は BLE キーボード切断**（ZMK 別プロファイル操作向け・自動再スキャンなし）／未接続時は BLE スキャン開始 |
| `Esc` | 直前のエディタへ戻る（BLE 未接続時・`TODAY.md` はリーダーへ） |

> **BLE キーボード未接続時**: `[+] 新規ノート作成`・編集モード遷移・文書/フォルダ名変更・新規フォルダ作成・検索などキーボード必須の項目と表示は自動的に非表示・無効化され、`BOOT` 短押しサブメニュー＋ロータリー操作のみで閲覧・`TODAY.md` チェック操作・`#TODO` 送信・フォルダ移動・ゴミ箱操作（移動/復元）・空フォルダ削除・同期・画面回転・BLE 再スキャン・設定ポータル起動まで完結します。また、BLE 接続中のサブメニューは「BLE キーボード切断」（編集画面では即保存＋リーダー遷移）に切り替わります。

### テキスト / Markdown リーダー
| 操作（キーボード / ロータリー） | 動作 |
|---|---|
| `↓` `j` / ロータリー `DOWN` | ページ内にチェックボックスがあれば次のチェックボックス行へ移動（末尾で次ページへ）、なければ次のページ |
| `↑` `k` / ロータリー `UP` | チェックボックス行選択中は前へ移動（先頭で選択解除）、未選択なら前のページ |
| `→` `PageDown` / `←` `PageUp` `BS` | ページ単位で次／前のページへ直接移動 |
| ロータリー `PUSH` / `Enter` / `Space` / `x` | チェックボックス行フォーカス時は **`[ ]` ↔ `[x]` をトグルして即時保存**（`TODAY.md` では次回同期時に Google Tasks へ反映）／未フォーカス時のロータリー `PUSH` はしおり保存してノート一覧へ |
| `/` (`Ctrl+F`) / `n` (`F3`) / `N` (`Shift+F3`) | ドキュメント内検索 / 次の一致ページへ / 前の一致ページへ |
| `m` / ロータリー `DOWN` 長押し | Markdown 描画 ↔ プレーンテキスト切替 |
| `1` `2` `3` / ロータリー `UP` 長押し | フォントサイズ切替 |
| `r` (`Ctrl+R`) / ロータリー `PUSH` 長押し | 横↔縦回転 |
| `Ctrl+K` / サブメニュー「Gemini 漢字変換 (全文)」 | ドキュメント全体の Gemini 漢字変換（通常ノートのみ、BLE 未接続でもロータリー押下で確定・BOOT 短押しで取消可能） |
| サブメニュー「TODO を GoogleTasks に送信」 | 通常ノートに `#TODO` 直下の対象行がある時のみ表示（送信成功行を自動削除＆`TODAY.md` 更新） |
| `Ctrl+G` | 同期（`TODAY.md` 閲覧中は **Calendar/Tasks のみ高速同期**、通常ノートは Google Drive 同期） |
| `e` (`Ctrl+M`) | エディタへ戻る（BLE キーボード接続時かつ通常ノートのみ有効、`TODAY.md` はリーダー専用） |
| `BOOT` 短押し / 長押し | **コンテキストサブメニュー表示**（モーダル表示中は閉じる） / **手動 Full Refresh** |
| `Esc` (`Ctrl+O`) | チェックボックス選択解除（未選択時はしおり保存してノート一覧へ） |

## クイックスタート

### 1. 日本語フォントパックの生成

`main/jp_fonts.bin` はリポジトリに含めていません。ビルド前に生成してください（Pillow + Noto Sans CJK JP が必要です。`Noto Sans CJK JP` で欠損する `☐`/`☑`/`✔`/`≒` 等の記号は、システムのフォールバックフォント（DejaVu Sans 等）または内蔵 1bpp 合成で自動補完されます）：

```bash
pip install -r tools/requirements.txt
python3 tools/gen_jp_fonts.py
```

### 2. Google 連携用 OAuth トークン生成（任意）

1. Google Cloud Console で Google Drive API・Google Calendar API・Google Tasks API を有効化し、OAuth 2.0 クライアント ID（デスクトップアプリ）の `credentials.json` を配置します（`.gitignore` 対象）。
2. PC 上で以下を実行して `token.json` を生成します（`ESPresso` で生成済みの `drive`/`calendar`/`tasks` 付き `token.json` もそのまま利用可能です）：
   ```bash
   python3 tools/generate_token.py
   ```
3. 端末の SoftAP 設定ポータル（`ESPresso-Deck-Setup` / `http://192.168.4.1`）で `token.json` の内容・同期先 Drive フォルダ（ID / URL / フォルダ名）・任意のタスクリスト名／カレンダー名を登録します。

### 3. ビルド & フラッシュ（ESP-IDF v5.x）

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

`main/jp_fonts.bin` が存在する場合、`idf.py flash` 時に `fonts` パーティション（`0x320000`, 6MB）へ自動で書き込まれます。

### 4. ホスト側ユニットテスト

フォントキャッシュ・ZMK NKRO パーサ・ローマ字エンジン・Gap Buffer・Markdown リーダー・Gemini 漢字変換・Google Drive 3-Way 同期・`TODAY.md` Calendar/Tasks GTD フィルタ・ファイル管理＆縦横レイアウト・サブメニューを PC 上で一括検証できます（Phase 4・5・Today テストは `libcjson-dev` が必要です）：

```bash
mkdir -p tests/host/build
gcc -O2 -Wall -Wextra -Werror -DEPDF_HOST_TEST -Imain \
    tests/host/test_font_and_gfx.c main/epd_jp_font.c main/epd_gfx.c \
    -o tests/host/build/test_font_and_gfx
./tests/host/build/test_font_and_gfx main/jp_fonts.bin

gcc -O2 -Wall -Wextra -Werror -DEPDF_HOST_TEST -DDECK_HOST_TEST -Imain \
    tests/host/test_phase2.c main/ble_hid_kbd.c main/jp_input.c \
    main/doc_buffer.c main/editor_ui.c main/epd_jp_font.c main/epd_gfx.c \
    -o tests/host/build/test_phase2
./tests/host/build/test_phase2 main/jp_fonts.bin

gcc -O2 -Wall -Wextra -Werror -DEPDF_HOST_TEST -DDECK_HOST_TEST -DMD4C_USE_UTF8 \
    -Imain -Icomponents/md4c \
    tests/host/test_phase3.c main/reader_engine.c components/md4c/md4c.c \
    main/epd_jp_font.c main/epd_gfx.c \
    -o tests/host/build/test_phase3
./tests/host/build/test_phase3 main/jp_fonts.bin

gcc -O2 -Wall -Wextra -Werror -DEPDF_HOST_TEST -DDECK_HOST_TEST -Imain -I/usr/include/cjson \
    tests/host/test_phase4.c main/gemini_kanji.c main/editor_ui.c main/ble_hid_kbd.c \
    main/jp_input.c main/doc_buffer.c main/epd_jp_font.c main/epd_gfx.c \
    -lcjson -lm -o tests/host/build/test_phase4
./tests/host/build/test_phase4 main/jp_fonts.bin

gcc -O2 -Wall -Wextra -Werror -DEPDF_HOST_TEST -DDECK_HOST_TEST -Imain -I/usr/include/cjson \
    tests/host/test_phase5.c main/gdrive_sync.c main/editor_ui.c main/ble_hid_kbd.c \
    main/jp_input.c main/doc_buffer.c main/epd_jp_font.c main/epd_gfx.c \
    -lcjson -o tests/host/build/test_phase5
./tests/host/build/test_phase5 main/jp_fonts.bin

gcc -O2 -Wall -Wextra -Werror -DEPDF_HOST_TEST -DDECK_HOST_TEST -DMD4C_USE_UTF8 \
    -Imain -Icomponents/md4c -I/usr/include/cjson \
    tests/host/test_today_sync.c main/today_sync.c main/reader_engine.c \
    main/submenu_model.c components/md4c/md4c.c main/epd_jp_font.c main/epd_gfx.c \
    -lcjson -o tests/host/build/test_today_sync
./tests/host/build/test_today_sync main/jp_fonts.bin

gcc -O2 -Wall -Wextra -Werror -DEPDF_HOST_TEST -DDECK_HOST_TEST -DMD4C_USE_UTF8 \
    -Imain -Icomponents/md4c \
    tests/host/test_file_manager.c main/sd_storage.c main/wifi_manager.c main/submenu_model.c \
    main/editor_ui.c main/doc_buffer.c main/jp_input.c main/reader_engine.c \
    components/md4c/md4c.c main/epd_jp_font.c main/epd_gfx.c \
    -o tests/host/build/test_file_manager
./tests/host/build/test_file_manager main/jp_fonts.bin
```

## セキュリティ / 公開前提の運用ルール

認証情報（`credentials.json`, `token.json`, `.env`, API キー等）はすべて `.gitignore` で除外されています。設定値は端末の NVS（SoftAP 設定ポータル経由）または実行時設定でのみ扱います。

## ライセンス

本プロジェクトは **MIT License** の下で公開されます（詳細は [LICENSE](LICENSE) を参照）。

- 同梱外部ライブラリ: [md4c](components/md4c/LICENSE.md)（MIT License）
- フォントデータ（`main/jp_fonts.bin`）は本リポジトリに含めず再配布しません。ビルド前に各自の環境で `tools/gen_jp_fonts.py` を用いて生成してください（標準設定では SIL OFL-1.1 の Noto Sans CJK JP を参照します）。
