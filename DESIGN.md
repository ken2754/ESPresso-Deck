# ESPresso-Deck 設計書 (Architecture & Conventions)

## 1. ターゲットハードウェア

- **Board**: Waveshare ESP32-S3-ePaper-3.97 (`ESP32-S3-WROOM-1-N16R8`)
- **Memory**: 512KB Internal SRAM / 8MB Octal PSRAM (80MHz) / 16MB External Flash
- **Display**: 3.97" 800×480 E-Paper (`SSD1677`, `SPI2_HOST`), 1bpp Mode 1 Full / Mode 2 Differential Partial Refresh
- **Storage**: MicroSD (`SDSPI` on `SPI3_HOST`, FAT32 + UTF-8 LFN + PCF85063 UTC `get_fattime`)
- **PMIC / RTC**: `AXP2101` (I2C `0x34`, IRQ `GP38`) / `PCF85063` (I2C `0x51`) — I2C (`GP41`/`GP42`) はミューテックス排他必須
- **Audio PA**: `NS4150B` (`GP39`) は常時 LOW 固定（Deep Sleep ホールド含む）
- **Controls**: 3方向ロータリー (`GP4`/`GP5`/`GP6`), `BOOT` (`GP0`, Deep Sleep EXT0 復帰), `PWR` (AXP2101 PEK)

ピン定義は [main/board_pins.h](main/board_pins.h) に一元管理し、ソース内のハードコードを禁止する。

## 2. Flash パーティション設計 (16MB)

| Name | Offset | Size | 用途 |
|---|---|---|---|
| `nvs` | `0x9000` | 64 KB | NimBLE ボンド、Wi-Fi、OAuth、Drive Folder ID、Gemini 設定 |
| `phy_init` | `0x19000` | 4 KB | RF 校正データ |
| `factory` | `0x20000` | 3 MB | ファームウェア本体 |
| `fonts` | `0x320000` | 6 MB | `EPDF` v1 日本語フォントパック (`jp_fonts.bin`) |

## 3. 日本語フォント & 2層キャッシュ

- **収録セット**: `jp_16_reg`, `jp_20_reg`, `jp_24_reg`, `jp_20_bold`, `jp_24_bold`, `jp_32_bold`, `jp_16_mono`（JIS 第1・第2水準 + CP932 + Markdown 記号）
- **L1 (Internal SRAM, 32KB)**: アクティブフォントの ASCII (`0x20..0x7E`) + 和文記号・ひらがな・カタカナ (`U+3000..U+30FF`) 351文字を O(1) 配列キャッシュ
- **L2 (PSRAM, 512KB / 4096 slots)**: 漢字・他書体向け 2-way ハッシュキャッシュ
- **Base (Flash `esp_partition_mmap`)**: キャッシュミス時のアドレス直接参照

## 4. 開発フェーズ

1. **Phase 1**: BSP 移植、4方向回転＋網掛けグラフィクス、`fonts` パーティション + L1/L2 キャッシュ、SD ストレージ基盤
2. **Phase 2**: NimBLE `esp_hidh` (ZMK NKRO/6KRO + US 配列)、EN/かな/カナ入力エンジン、PSRAM Gap Buffer エディタ、非同期 Partial Refresh
3. **Phase 3**: `md4c` による Markdown レンダリング、日本語禁則処理、ページネーション・しおり、ロータリー単体リーダー操作
4. **Phase 4**: オンデマンド Wi-Fi + Gemini API (`gemini-3.5-flash-lite` / `gemini-helium`) による段落/全体チャンク漢字変換＋履歴バックアップ
5. **Phase 5**: Google Drive API v3 任意フォルダ 3-Way 双方向同期（Refresh Token 方式 + 競合ファイル保護）& 省電力チューニング
