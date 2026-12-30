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
  - PSRAM 上の UTF-8 対応 **Gap Buffer + Undo/Redo (128 ステップ)**、3 バッファ非同期 Partial Refresh（編集中は自動全体再描画なし・書き出しのリズム優先、必要時のみ `BOOT` ボタン／`Ctrl+L` で手動フルリフレッシュ）、SD 自動保存（5 秒デバウンス）
  - ロータリーボタン & キーボード両対応のノート一覧・ファイル管理 UI（最終更新日時表示・降順ソート固定、英数リネーム、最大 4 階層のフォルダ作成／改名／移動／空フォルダ削除）
  - 縦横全画面共通で BLE・バッテリー状態をタイトル行右上に配置（縦画面では自動省略表示）
- **Phase 3（完了）: テキストリーダー & Markdown (`.md`) レンダリング (`md4c`)**
  - MIT ライセンスの C99 パーサ `md4c`（CommonMark + GFM: 見出し H1〜H3、太字、斜体、取り消し線、引用、箇条書き・タスクリスト `☐`/`☑`、25% 網掛けコードブロック、水平線、テーブル）を組み込み
  - **日本語禁則処理**（行頭禁則・行末禁則）＋ 英文ワードラップ ＋ 見出し孤立防止ページネーション
  - `/sdcard/.meta/bookmarks.json` によるパーミル（0〜1000）読書位置保存（縦横回転・フォントサイズ変更しても同じ位置を復元）
  - キーボード未接続時は **本体 3 方向ロータリーボタン単体** で電子書籍リーダーとして完結
- **Phase 4（完了）: オンデマンド Wi-Fi（5 AP 最強 RSSI 自動選択）& Gemini API 漢字変換**
  - SoftAP 設定ポータル（`ESPresso-Deck-Setup` / `http://192.168.4.1`）で **最大 5 つの Wi-Fi AP**・Gemini API キー・モデル（デフォルト **`gemini-3.8-flash`**、`gemini-helium` 切替可）・Google OAuth `token.json`・Google Drive フォルダ設定を NVS に保存（ロータリー `UP` を押しながら起動、または `Ctrl+Shift+W`）
  - 通常執筆・閲覧時は Wi-Fi RF を完全停止し、通信時のみ周辺 AP を高速スキャン → 登録済み（最大 5 件）の中で **最も電波強度（RSSI）が高い AP のチャンネル／BSSID へ直接接続** → SNTP 時刻合わせ → 完了後に即切断
  - カーソル段落変換 (`Ctrl+Shift+K`) および文書全体の段落・見出し境界チャンク変換 (`Ctrl+K`)、Markdown 記法保持プロンプト、変換前の `/sdcard/.history/*.bak` 自動バックアップ、変換直後の確定 (`Enter`) / ロールバック (`Esc` / `Ctrl+Z`) 確認 UI
- **Phase 5（完了）: Google Drive 任意ディレクトリ 3-Way 双方向同期 & スリープ運用**
  - `ESPresso` 踏襲の Refresh Token 方式（[tools/generate_token.py](tools/generate_token.py) で `drive` スコープの `token.json` を生成し Web ポータルから登録）
  - 任意の Google Drive フォルダを **フォルダ ID / フォルダ URL / フォルダ名** のいずれでも指定可能（フォルダ名指定で未作成なら自動作成、最大 4 階層のサブディレクトリ再帰同期対応）
  - `/sdcard/.sync/state.json` ベースライン＋RFC 1321 MD5 による **3-Way 双方向同期**：双方変更時はローカル版を `*.conflict-YYYYMMDD-HHMM.md` に退避して Drive にもアップロードしデータ消失を防止、削除時は Drive 側をゴミ箱移動（`trashed=true`）・ローカル側は `.history/` にバックアップ
  - エディタ/リーダーで `Ctrl+G`、ノート一覧で `g` またはロータリー `UP` 長押しによりオンデマンド Wi-Fi 接続→同期→即 Wi-Fi 切断
  - スリープ遷移時はドキュメントを自動保存してリーダー表示へ切替え、メニューからのスリープ時はドキュメント件数・最終更新日時・最終同期日時を表示するスプラッシュ画面を描画（復帰時は直前の画面を復元＋BLE 自動スキャン）

## 操作ショートカット（US 配列 & ロータリーボタン）

### エディタ
| キー | 動作 |
|---|---|
| `Ctrl+Space` / `CapsLock` | 入力モード切替 (`EN ↔ かな ↔ カナ`) |
| `LANG1` / `LANG2` | `LANG1`: `かな`（`かな`中は`カナ`へトグル） / `LANG2`: `EN`（ZMK 拡張 NKRO 対応） |
| `Ctrl+S` / `Ctrl+N` / `Ctrl+O` (`Esc`) | 手動保存 / 新規ノート作成 / ノート一覧 |
| `Ctrl+M` | Markdown / テキストリーダー表示へ切替 |
| `Ctrl+K` / `Ctrl+Shift+K` | Gemini 漢字変換メニュー（段落／全文） / カーソル段落の即変換 |
| `Ctrl+G` | Google Drive 双方向同期（オンデマンド Wi-Fi） |
| `Ctrl+Shift+W`（または起動時ロータリー `UP`） | SoftAP 設定ポータル起動 (`ESPresso-Deck-Setup`) |
| `Ctrl+Z` / `Ctrl+Y` | Undo / Redo（変換直後の確認時はロールバック） |
| `Ctrl+1` / `Ctrl+2` / `Ctrl+3` | フォントサイズ切替 (16px / 20px / 24px + SRAM L1 更新) |
| `Ctrl+R` / `Ctrl+L`（または本体 `BOOT` ボタン） | 画面回転 (横 800×480 ↔ 縦 480×800) / 手動 Full Refresh |
| `Ctrl+B` / `Ctrl+Shift+B` | BLE スキャン開始 / ボンド全消去＆再スキャン |

### ノート一覧（最終更新日時の降順ソート固定・最大 4 階層）
| 操作（キーボード / ロータリー） | 動作 |
|---|---|
| `↑` `↓` `k` `j` / ロータリー `UP` `DOWN` | カーソル移動 |
| `Enter` / ロータリー `PUSH` | 新規ノート作成 / フォルダへ移動 / ドキュメントを開く |
| `r` | ドキュメントをリーダー表示で開く |
| `BS` / `←` / `h` | 上のフォルダへ戻る |
| `→` / `l` | 選択中フォルダへ入る |
| `n` / `F2` | 文書名・フォルダ名のリネーム（英数字・`-`・`_`・`.`） |
| `m` | 選択中ドキュメントのフォルダ移動先を選択 |
| `f` | 新規フォルダ作成（最大 4 階層まで・英数のみ） |
| `d` | 選択中フォルダの削除（**中身が空の場合のみ有効**） |
| `g` (`Ctrl+G`) / ロータリー `UP` 長押し | Google Drive 双方向同期 |
| `Ctrl+R` / `Ctrl+L` | 横↔縦回転 / Full Refresh |
| `BOOT` 短押し / 長押し | 手動 Full Refresh（モーダル表示中は閉じる） / **コンテキストサブメニュー表示** |
| ロータリー `PUSH` 長押し | BLE キーボードスキャン開始 |
| `Esc` | 直前のエディタへ戻る（BLE 未接続時はリーダーへ） |

> **BLE キーボード未接続時**: `[+] 新規ノート作成`・編集モード遷移・文書/フォルダ名変更・新規フォルダ作成などキーボード必須の項目と表示は自動的に非表示・無効化され、`BOOT` 長押しサブメニュー＋ロータリー操作のみで閲覧・フォルダ移動・空フォルダ削除・Google Drive 同期・画面回転・BLE 再スキャン・設定ポータル起動まで完結します。

### テキスト / Markdown リーダー
| 操作（キーボード / ロータリー） | 動作 |
|---|---|
| `→` `↓` `Space` `j` / ロータリー `DOWN` | 次のページ |
| `←` `↑` `BS` `k` / ロータリー `UP` | 前のページ |
| `m` / ロータリー `DOWN` 長押し | Markdown 描画 ↔ プレーンテキスト切替 |
| `1` `2` `3` / ロータリー `UP` 長押し | フォントサイズ切替 |
| `r` (`Ctrl+R`) / ロータリー `PUSH` 長押し | 横↔縦回転 |
| `Ctrl+G` | Google Drive 双方向同期 |
| `e` (`Ctrl+M`) | エディタへ戻る（BLE キーボード接続時のみ有効） |
| `BOOT` 短押し / 長押し | 手動 Full Refresh（モーダル表示中は閉じる） / **コンテキストサブメニュー表示** |
| `Esc` (`Ctrl+O`) / ロータリー `PUSH` | しおり保存してノート一覧へ |

## クイックスタート

### 1. 日本語フォントパックの生成

`main/jp_fonts.bin` はリポジトリに含めていません。ビルド前に生成してください（Pillow + Noto Sans CJK JP が必要です）：

```bash
pip install -r tools/requirements.txt
python3 tools/gen_jp_fonts.py
```

### 2. Google Drive 同期用 OAuth トークン生成（任意）

1. Google Cloud Console で Google Drive API を有効化し、OAuth 2.0 クライアント ID（デスクトップアプリ）の `credentials.json` を配置します（`.gitignore` 対象）。
2. PC 上で以下を実行して `token.json` を生成します：
   ```bash
   python3 tools/generate_token.py
   ```
3. 端末の SoftAP 設定ポータル（`ESPresso-Deck-Setup` / `http://192.168.4.1`）で `token.json` の内容と同期先フォルダ（ID / URL / フォルダ名）を登録します。

### 3. ビルド & フラッシュ（ESP-IDF v5.x）

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

`main/jp_fonts.bin` が存在する場合、`idf.py flash` 時に `fonts` パーティション（`0x320000`, 6MB）へ自動で書き込まれます。

### 4. ホスト側ユニットテスト

フォントキャッシュ・ZMK NKRO パーサ・ローマ字エンジン・Gap Buffer・Markdown リーダー・Gemini 漢字変換・Google Drive 3-Way 同期・ファイル管理＆縦横レイアウト・サブメニューを PC 上で一括検証できます（Phase 4・5 テストは `libcjson-dev` が必要です）：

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
