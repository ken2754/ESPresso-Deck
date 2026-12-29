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
  - NimBLE + `esp_hidh` による ZMK ペアリング・NVS ボンド永続化・自動再接続
  - **ZMK NKRO**（標準 15 バイト / 拡張 21 バイト `LANG1`/`LANG2`）および Boot 6KRO 自動判別、US 配列対応
  - **英数 (`EN`) / ひらがな (`かな`) / カタカナ (`カナ`)** リアルタイムローマ字変換エンジン（促音・撥音 `nn`/`n'`・和文句読点・Markdown 記号パススルー対応）
  - PSRAM 上の UTF-8 対応 **Gap Buffer + Undo/Redo (128 ステップ)**、3 バッファ非同期 Partial Refresh、SD 自動保存（5 秒デバウンス）
  - ロータリーボタン & キーボード両対応のノート一覧・新規作成 UI
- **Phase 3（予定）: テキストリーダー & Markdown (`.md`) レンダリング (`md4c`)**
- **Phase 4（予定）: オンデマンド Wi-Fi & Gemini API 漢字変換**
- **Phase 5（予定）: Google Drive 任意ディレクトリ双方向同期 (Refresh Token 方式)**

## エディタ操作ショートカット（US 配列）

| キー | 動作 |
|---|---|
| `Ctrl+Space` / `CapsLock` | 入力モード切替 (`EN ↔ かな ↔ カナ`) |
| `LANG1` / `LANG2` | 直接切替 (`かな` / `EN`、ZMK 拡張 NKRO 対応) |
| `Ctrl+S` / `Ctrl+N` / `Ctrl+O` (`Esc`) | 手動保存 / 新規ノート作成 / ノート一覧 |
| `Ctrl+Z` / `Ctrl+Y` | Undo / Redo |
| `Ctrl+1` / `Ctrl+2` / `Ctrl+3` | フォントサイズ切替 (16px / 20px / 24px + SRAM L1 更新) |
| `Ctrl+R` / `Ctrl+L` | 画面回転 (横 800×480 ↔ 縦 480×800) / Full Refresh |
| `Ctrl+B` / `Ctrl+Shift+B` | BLE スキャン開始 / ボンド全消去＆再スキャン |

## クイックスタート

### 1. 日本語フォントパックの生成

`main/jp_fonts.bin` はリポジトリに含めていません。ビルド前に生成してください（Pillow + Noto Sans CJK JP が必要です）：

```bash
python3 tools/gen_jp_fonts.py
```

### 2. ビルド & フラッシュ（ESP-IDF v5.x）

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

`main/jp_fonts.bin` が存在する場合、`idf.py flash` 時に `fonts` パーティション（`0x320000`, 6MB）へ自動で書き込まれます。

### 3. ホスト側ユニットテスト

フォントキャッシュ・ZMK NKRO パーサ・ローマ字エンジン・Gap Buffer・エディタ描画を PC 上で一括検証できます：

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
```

## セキュリティ / 公開前提の運用ルール

認証情報（`credentials.json`, `token.json`, `.env`, API キー等）はすべて `.gitignore` で除外されています。設定値は端末の NVS（SoftAP 設定ポータル経由）または実行時設定でのみ扱います。
