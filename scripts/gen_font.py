#!/usr/bin/env python3
"""Generate main/ui/font_data.h and main/ui/font_kern_data.h from FONT_PATH.

Rasterizes the configured font (default: Noto Sans — Google's humanist sans,
OFL 1.1) into the compact bitmap format used by the
firmware's font layer: each glyph stores its ink bounding box plus a
row-major array of per-pixel anti-aliased ink coverage. Also measures the
font's kerning for every character-set pair — through the very same FreeType
instance that rasterizes the glyphs, so the deltas match what shaping would
apply — and writes the pair table to font_kern_data.h. Run this whenever you
change the font file or the SIZE/WEIGHT constants below:

    python3 scripts/gen_font.py

Requires Pillow (pip install pillow).
"""
import pathlib
import sys

from PIL import Image, ImageDraw, ImageFont

ROOT = pathlib.Path(__file__).resolve().parent.parent
FONT_PATH = ROOT / "fonts" / "NotoSans.ttf"
OUT_PATH = ROOT / "main" / "ui" / "font_data.h"
KERN_OUT_PATH = ROOT / "main" / "ui" / "font_kern_data.h"

# Render size in pixels (em size). Larger = bigger glyphs, more flash usage.
SIZE = 14
# Variable-font weight axis value (Noto Sans: wght 100..900, default 400).
# None = use the font's default instance as-is.
WEIGHT = None
# Headroom above the cell top so overshooting glyphs are never clipped.
HEADROOM = 8

# Character set: printable ASCII, Latin-1 Supplement (covers ä ö ü ß ÿ and
# most western European characters), plus a few typographic marks common in
# German text, plus the digit blocks Mealie uses for formatted quantities
# (¹⁄₂-style fractions arrive as superscript/subscript digits, e.g. the
# subscript ₂ in "¹/₂ Zwiebel" — without these they render as "?").
CHARS = (
    list(range(0x20, 0x7F))          # ASCII printable
    + list(range(0xA0, 0x100))       # Latin-1 Supplement
    + [0x0178]                       # Ÿ
    + [0x20AC]                       # €
    + [0x201A, 0x201E]               # ‚ „
    + [0x2018, 0x2019]               # ' '
    + [0x201C, 0x201D]               # " "
    + [0x2013, 0x2014]               # – —
    + [0x2026]                       # …
    + [0x2022]                       # •
    + list(range(0x2080, 0x208A))     # ₀₁₂₃₄₅₆₇₈₉ subscript digits
    + [0x2070] + list(range(0x2074, 0x207A))
                                      # ⁰ ⁴⁵⁶⁷⁸⁹ superscript digits
                                      # (¹²³ are U+00B9/B2/B3, already in
                                      #  Latin-1 above)
    + [0x2044]                       # ⁄ fraction slash
    + list(range(0x2150, 0x2160))     # ⅐…⅞ vulgar fractions
)


def coverage_rows(pixels):
    """Return an 'L'-mode image region as row-major coverage bytes.

    Each byte is one pixel's anti-aliased ink coverage (0 = no ink,
    255 = full ink), row-major with width bytes per row.
    """
    return pixels.tobytes()


def thresholded_bbox(img, threshold=32):
    """Bounding box of the pixels at or above the coverage threshold.

    Matches the threshold the canvas renderer uses to skip faint pixels, so
    glyph placement is not shifted by the anti-aliasing halo.
    """
    return img.point(lambda v: 255 if v >= threshold else 0).getbbox()


def measure_kerning(font, chars):
    """Measure the font's kerning for every ordered code-point pair.

    Uses the same FreeType instance (and weight axis) that rasterizes the
    glyphs, so the deltas are exactly what shaping applies: the adjustment
    between adjacent glyphs a and b is getlength(a+b) - getlength(a) -
    getlength(b), rounded to whole pixels — the same integer convention as
    the glyph advances. Returns [(left, right, delta), ...] sorted by
    (left, right); zero-delta pairs are dropped.
    """
    singles = {cp: font.getlength(chr(cp)) for cp in chars}
    pairs = []
    for a in chars:
        for b in chars:
            delta = round(font.getlength(chr(a) + chr(b)) -
                          singles[a] - singles[b])
            if delta:
                pairs.append((a, b, delta))
    pairs.sort()
    return pairs


def emit_kern_header(path, pairs):
    if not pairs:
        # A font without kerning would yield a zero-sized array, which breaks
        # the sizeof-derived count in C++; store one never-matching sentinel.
        pairs = [(0, 0, 0)]
    lines = [
        f"// Auto-generated from fonts/{FONT_PATH.name} by gen_font.py.",
        "// Do not edit; re-run the script instead.",
        "",
        "#pragma once",
        "",
        '#include "font.h"',
        "",
        "// Kerning pairs sorted by (left, right); binary-searched by",
        "// font_pair_kerning() in font.cpp. `delta` is the pen adjustment in",
        "// font pixels at the render size — the same units as the glyph",
        "// advances. Only pairs within the generated charset are stored.",
        "static constexpr KernPair kKernPairs[] = {",
        "    // left    right   delta",
    ]
    for left, right, delta in pairs:
        lines.append(f"    {{0x{left:04X}, 0x{right:04X}, {delta}}},")
    lines.append("};")
    lines.append("")
    lines.append("constexpr size_t kKernPairCount =")
    lines.append("    sizeof(kKernPairs) / sizeof(kKernPairs[0]);")
    lines.append("")
    path.write_text("\n".join(lines))


def main():
    if not FONT_PATH.exists():
        print(f"error: {FONT_PATH} not found", file=sys.stderr)
        return 1

    font = ImageFont.truetype(str(FONT_PATH), SIZE)
    if WEIGHT is not None:
        try:
            font.set_variation_by_axes([WEIGHT])
        except OSError:
            print(f"warning: could not set weight axis to {WEIGHT}; "
                  f"using default instance {font.getname()}")
    ascent, descent = font.getmetrics()
    cell_top = HEADROOM  # y of the cell top in the scratch image
    baseline_y = cell_top + ascent

    def ink_height_above_baseline(ch):
        """Ink height of ch above the baseline, from a test render."""
        probe = Image.new("L", (SIZE * 4, SIZE * 4), 0)
        probe_draw = ImageDraw.Draw(probe)
        probe_draw.text((HEADROOM, baseline_y), ch, font=font, fill=255,
                        anchor="ls")
        bbox = thresholded_bbox(probe)
        if bbox is None:
            return 0
        return baseline_y - bbox[1]

    x_height = ink_height_above_baseline("x")
    cap_height = ink_height_above_baseline("H")

    glyphs = []  # (codepoint, width, height, dx, dy, advance, rows bytes)
    missing = []
    all_rows = bytearray()
    offsets = {}

    for cp in sorted(set(CHARS)):
        ch = chr(cp)
        img = Image.new("L", (SIZE * 4, SIZE * 4), 0)
        draw = ImageDraw.Draw(img)
        # anchor "ls": x is the pen position, y is the baseline
        draw.text((HEADROOM, cell_top + ascent), ch, font=font, fill=255,
                  anchor="ls")
        advance = round(font.getlength(ch))
        bbox = thresholded_bbox(img)
        if bbox is None:
            # No ink: space-like glyph (or a glyph the font lacks).
            if cp not in (0x20, 0xA0):
                missing.append(cp)
            glyphs.append((cp, 0, 0, 0, 0, advance, b""))
            continue
        x0, y0, x1, y1 = bbox
        width, height = x1 - x0, y1 - y0
        dx = x0 - HEADROOM               # ink left edge vs. pen position
        dy = y0 - cell_top               # ink top vs. cell top (negative ok)
        rows = coverage_rows(img.crop((x0, y0, x1, y1)))
        offsets[cp] = len(all_rows)
        all_rows.extend(rows)
        glyphs.append((cp, width, height, dx, dy, advance, rows))

    if missing:
        print(f"warning: font lacks glyphs for: "
              f"{' '.join(f'U+{cp:04X}' for cp in missing)}")

    kern_pairs = measure_kerning(font, sorted(set(CHARS)))
    emit_kern_header(KERN_OUT_PATH, kern_pairs)

    lines = [
        f"// Auto-generated from fonts/{FONT_PATH.name} by gen_font.py.",
        "// Do not edit; re-run the script instead.",
        "#pragma once",
        "",
        '#include "font.h"',
        "",
        f"constexpr int kFontRenderSize = {SIZE};",
        f"constexpr int kFontAscent = {ascent};",
        f"constexpr int kFontDescent = {descent};",
        f"constexpr int kFontXHeight = {x_height};",
        f"constexpr int kFontCapHeight = {cap_height};",
        "",
        "// Per-pixel ink coverage (0 = no ink, 255 = full ink), row-major,",
        "// width bytes per row.",
        "static constexpr uint8_t kFontRows[] = {",
    ]
    for i in range(0, len(all_rows), 16):
        chunk = all_rows[i:i + 16]
        lines.append("    " + " ".join(f"0x{b:02X}," for b in chunk))
    lines.append("};")
    lines.append("")
    lines.append("// Glyph table, sorted by code point (binary-searched).")
    lines.append("static constexpr FontGlyph kFontGlyphTable[] = {")
    lines.append("    // codepoint  w  h   dx  dy  adv  rows")
    for cp, width, height, dx, dy, advance, rows in glyphs:
        if rows:
            rows_expr = f"&kFontRows[{offsets[cp]}]"
        else:
            rows_expr = "nullptr"
        lines.append(
            f"    {{0x{cp:04X}, {width}, {height}, {dx}, {dy}, "
            f"{advance}, {rows_expr}}},"
        )
    lines.append("};")
    lines.append("")
    lines.append("constexpr size_t kFontGlyphCount =")
    lines.append("    sizeof(kFontGlyphTable) / sizeof(kFontGlyphTable[0]);")
    lines.append("")

    OUT_PATH.write_text("\n".join(lines))
    inked = sum(1 for g in glyphs if g[1] > 0)
    print(f"Wrote {OUT_PATH}: {len(glyphs)} glyphs ({inked} with ink), "
          f"{len(all_rows)} coverage bytes, cell={ascent + descent}px "
          f"(ascent {ascent}, descent {descent})")
    tight = sum(1 for _, _, d in kern_pairs if d < 0)
    loose = sum(1 for _, _, d in kern_pairs if d > 0)
    print(f"Wrote {KERN_OUT_PATH}: {len(kern_pairs)} kern pairs "
          f"({tight} tightening, {loose} loosening)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
