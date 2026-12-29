#!/usr/bin/env python3
"""
Generate 1bpp Japanese bitmap font pack (jp_fonts.bin) for ESPresso-Deck's
dedicated 6MB 'fonts' flash partition (EPDF v1 binary format).

Default font set (Noto Sans CJK JP Regular, Bold, and Mono):
  - jp_16_reg  : 16px Regular (status bar, file list metadata, compact reader)
  - jp_20_reg  : 20px Regular (reader / portrait body)
  - jp_24_reg  : 24px Regular (writer's deck default editor & body)
  - jp_20_bold : 20px Bold    (Markdown H3 & inline **bold**)
  - jp_24_bold : 24px Bold    (Markdown H2 & headers)
  - jp_32_bold : 32px Bold    (Markdown H1 & titles)
  - jp_16_mono : 16px Mono    (Markdown code blocks & inline `code`)

Binary format ("EPDF" v1, little-endian, 4-byte aligned, ESPresso compatible):
  Header:
    magic[4]      = "EPDF"
    version       = uint16 (1)
    font_count    = uint16
    entries[font_count]:
      name[16]      (null-padded ASCII)
      line_height   (uint8)
      ascent        (uint8)
      descent       (uint8)
      reserved      (uint8)
      glyph_count   (uint32)
      glyphs_offset (uint32, from file start)
      bitmap_offset (uint32, from file start)
      bitmap_size   (uint32)
  Glyph table (sorted by codepoint ascending, 16 bytes each):
    codepoint     (uint32)
    bitmap_offset (uint32, relative to font's bitmap_offset)
    width         (uint8)
    height        (uint8)
    x_offset      (int8)
    y_offset      (int8)
    x_advance     (uint8)
    reserved[3]   (uint8[3])
"""

import argparse
import os
import struct
from PIL import Image, ImageDraw, ImageFont

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(SCRIPT_DIR, ".."))
DEFAULT_OUT = os.path.join(REPO_ROOT, "main", "jp_fonts.bin")

FONT_REG_CANDIDATES = [
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
]

FONT_BOLD_CANDIDATES = [
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc",
    "/usr/share/fonts/truetype/noto/NotoSansCJK-Bold.ttc",
    "/usr/share/fonts/noto-cjk/NotoSansCJK-Bold.ttc",
]


def pick_font(candidates):
    for p in candidates:
        if os.path.exists(p):
            return p
    raise FileNotFoundError(f"None of font candidates found: {candidates}")


def find_ttc_index(font_path: str, prefer_mono: bool = False) -> int:
    """Locate Noto Sans (Mono) CJK JP face index inside a TTC collection."""
    if not font_path.lower().endswith(".ttc"):
        return 0
    for idx in range(16):
        try:
            f = ImageFont.truetype(font_path, 16, index=idx)
            family, _style = f.getname()
            is_jp = "JP" in family
            is_mono = "Mono" in family
            if is_jp and (is_mono == prefer_mono):
                return idx
        except Exception:
            break
    return 0


def collect_codepoints():
    cps = set()

    # Printable ASCII
    for c in range(0x20, 0x7F):
        cps.add(c)

    # Common typography, Markdown & UI symbols
    extra = [
        0x00A5,  # Yen sign
        0x00B0,  # Degree
        0x00D7,  # Multiplication
        0x00F7,  # Division
        0x2010, 0x2013, 0x2014, 0x2015,  # Hyphens / dashes
        0x2018, 0x2019, 0x201C, 0x201D,  # Curly quotes
        0x2022,  # Bullet •
        0x2026,  # Horizontal ellipsis …
        0x203B,  # Reference mark ※
        0x2190, 0x2191, 0x2192, 0x2193,  # Arrows ← ↑ → ↓
        0x2212,  # Minus sign
        0x25A0, 0x25A1,  # Squares ■ □
        0x25B6, 0x25BC,  # Triangles ▶ ▼
        0x2605, 0x2606,  # Stars ★ ☆
        0x2610, 0x2611,  # Checkboxes ☐ ☑
        0x2713, 0x2714,  # Checkmarks ✓ ✔
        0x3000,  # Ideographic space
        0xFF5E,  # Fullwidth tilde ～
    ]
    cps.update(extra)

    # Halfwidth Katakana (U+FF61..U+FF9F)
    for c in range(0xFF61, 0xFFA0):
        cps.add(c)

    # JIS X 0208 via EUC-JP (Kana, symbols, JIS Level 1 & Level 2 Kanji)
    for b1 in range(0xA1, 0xFF):
        for b2 in range(0xA1, 0xFF):
            try:
                ch = bytes([b1, b2]).decode("euc_jp")
                if len(ch) == 1:
                    cps.add(ord(ch))
            except UnicodeDecodeError:
                pass

    # CP932 extensions (circled numbers, NEC special chars, common symbols)
    for lead in (0x87, 0xED, 0xEE, 0xFA, 0xFB, 0xFC):
        for trail in range(0x40, 0xFD):
            if trail == 0x7F:
                continue
            try:
                ch = bytes([lead, trail]).decode("cp932")
                if len(ch) == 1:
                    cps.add(ord(ch))
            except UnicodeDecodeError:
                pass

    return sorted(cps)


def rasterize_font(ttf_path: str, size_px: int, codepoints, face_index: int = 0):
    font = ImageFont.truetype(ttf_path, size_px, index=face_index)
    asc, desc = font.getmetrics()
    line_height = min(255, max(1, asc + desc))
    asc = min(255, max(0, asc))
    desc = min(255, max(0, desc))

    pad = max(8, size_px // 2)
    glyphs = []
    packed_bytes = bytearray()

    for cp in codepoints:
        ch = chr(cp)
        advance = max(1, min(255, int(round(font.getlength(ch)))))

        cw = max(size_px * 3, advance + pad * 2)
        ch_h = max(line_height + pad * 2, size_px * 2)
        img = Image.new("1", (cw, ch_h), 1)
        draw = ImageDraw.Draw(img)
        draw.fontmode = "1"
        draw.text((pad, pad), ch, font=font, fill=0)

        inv = img.point(lambda p: 255 if p == 0 else 0, mode="L")
        bbox = inv.getbbox()

        if bbox is None:
            glyphs.append((cp, 0, 0, 0, 0, 0, advance))
            continue

        x0, y0, x1, y1 = bbox
        gw = min(255, x1 - x0)
        gh = min(255, y1 - y0)
        x_off = max(-128, min(127, x0 - pad))
        y_off = max(-128, min(127, y0 - pad))

        row_bytes = (gw + 7) // 8
        offset = len(packed_bytes)

        # Fast row packing using raw bytes of 1-bit cropped region
        crop = img.crop((x0, y0, x0 + gw, y0 + gh))
        # Pillow "1" mode stores 0=black, 1=white MSB-first; invert so 1=foreground
        raw = crop.tobytes()
        if gw % 8 == 0:
            packed_bytes.extend(b ^ 0xFF for b in raw)
        else:
            last_mask = (0xFF << (8 - (gw % 8))) & 0xFF
            for row in range(gh):
                row_start = row * row_bytes
                for bx in range(row_bytes - 1):
                    packed_bytes.append(raw[row_start + bx] ^ 0xFF)
                packed_bytes.append((raw[row_start + row_bytes - 1] ^ 0xFF) & last_mask)

        glyphs.append((cp, offset, gw, gh, x_off, y_off, advance))

    return {
        "line_height": line_height,
        "ascent": asc,
        "descent": desc,
        "glyphs": glyphs,
        "bitmap": bytes(packed_bytes),
    }


def align4(n: int) -> int:
    return (n + 3) & ~3


def build_pack(specs, out_path: str):
    codepoints = collect_codepoints()
    print(f"Collected {len(codepoints)} codepoints.")

    rendered = []
    for name, ttf_path, size_px, face_index in specs:
        print(f"Rasterizing {name} ({os.path.basename(ttf_path)}[{face_index}], {size_px}px)...")
        data = rasterize_font(ttf_path, size_px, codepoints, face_index=face_index)
        rendered.append((name, data))
        print(f"  -> {len(data['glyphs'])} glyphs, {len(data['bitmap']) / 1024:.1f} KB bitmap")

    header_size = 8
    entry_size = 16 + 4 + 16  # 36 bytes
    cursor = align4(header_size + entry_size * len(rendered))
    payload_pad = cursor - (header_size + entry_size * len(rendered))

    entries_bin = bytearray()
    payload_bin = bytearray()

    for name, data in rendered:
        glyphs = data["glyphs"]
        bitmap = data["bitmap"]

        glyphs_offset = cursor
        glyphs_bytes = bytearray()
        for cp, boff, gw, gh, xoff, yoff, xadv in glyphs:
            glyphs_bytes += struct.pack("<IIBBbbB3x", cp, boff, gw, gh, xoff, yoff, xadv)
        cursor = align4(glyphs_offset + len(glyphs_bytes))
        pad_g = cursor - (glyphs_offset + len(glyphs_bytes))

        bitmap_offset = cursor
        cursor = align4(bitmap_offset + len(bitmap))
        pad_b = cursor - (bitmap_offset + len(bitmap))

        name_bytes = name.encode("ascii")[:15].ljust(16, b"\x00")
        entries_bin += struct.pack(
            "<16sBBBBIIII",
            name_bytes,
            data["line_height"],
            data["ascent"],
            data["descent"],
            0,
            len(glyphs),
            glyphs_offset,
            bitmap_offset,
            len(bitmap),
        )
        payload_bin += glyphs_bytes + (b"\x00" * pad_g) + bitmap + (b"\x00" * pad_b)

    header_bin = struct.pack("<4sHH", b"EPDF", 1, len(rendered))

    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(header_bin)
        f.write(entries_bin)
        if payload_pad:
            f.write(b"\x00" * payload_pad)
        f.write(payload_bin)

    total_bytes = os.path.getsize(out_path)
    max_part = 6 * 1024 * 1024
    print(f"Wrote {out_path} ({total_bytes / 1024:.1f} KB / {max_part / 1024:.0f} KB partition)")
    if total_bytes > max_part:
        raise RuntimeError(f"Font pack ({total_bytes} bytes) exceeds 6MB 'fonts' partition!")


def main():
    parser = argparse.ArgumentParser(description="Generate Japanese 1bpp EPDF font pack for ESPresso-Deck")
    parser.add_argument("-o", "--out", default=DEFAULT_OUT, help="Output binary path")
    parser.add_argument("--font-reg", default=None, help="Override Regular CJK font path")
    parser.add_argument("--font-bold", default=None, help="Override Bold CJK font path")
    parser.add_argument("--font-mono", default=None, help="Override Mono CJK font path")
    args = parser.parse_args()

    reg_ttf = args.font_reg if args.font_reg else pick_font(FONT_REG_CANDIDATES)
    bold_ttf = args.font_bold if args.font_bold else pick_font(FONT_BOLD_CANDIDATES)
    mono_ttf = args.font_mono if args.font_mono else reg_ttf

    reg_idx = find_ttc_index(reg_ttf, prefer_mono=False)
    bold_idx = find_ttc_index(bold_ttf, prefer_mono=False)
    mono_idx = find_ttc_index(mono_ttf, prefer_mono=True)

    specs = [
        ("jp_16_reg",  reg_ttf,  16, reg_idx),
        ("jp_20_reg",  reg_ttf,  20, reg_idx),
        ("jp_24_reg",  reg_ttf,  24, reg_idx),
        ("jp_20_bold", bold_ttf, 20, bold_idx),
        ("jp_24_bold", bold_ttf, 24, bold_idx),
        ("jp_32_bold", bold_ttf, 32, bold_idx),
        ("jp_16_mono", mono_ttf, 16, mono_idx),
    ]
    build_pack(specs, args.out)


if __name__ == "__main__":
    main()
