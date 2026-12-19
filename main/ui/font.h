#pragma once

#include <cstdint>

// A single glyph rasterized from fonts/Bitter.ttf by scripts/gen_font.py.
// Glyphs have variable width; `rows` holds width * height per-pixel ink
// coverage (0 = no ink, 255 = full ink), row-major, one byte per pixel.
struct FontGlyph {
    uint32_t codepoint;
    uint8_t width;    // ink width in pixels (0 for blank glyphs like space)
    uint8_t height;   // ink height in pixels
    int8_t dx;        // ink left edge relative to the pen position
    int8_t dy;        // ink top edge relative to the cell top
    uint8_t advance;  // pen advance in pixels
    const uint8_t *rows;
};

// One kerning pair: the pen adjustment between two adjacent code points, in
// font pixels at the generated render size (the same units as
// FontGlyph::advance). Negative tightens, positive loosens.
struct KernPair {
    uint32_t left;
    uint32_t right;
    int8_t delta;
};

// Extra blank pixels inserted between glyphs, in addition to the font's
// own advance. Scaled along with the glyph.
constexpr uint8_t kFontSpacing = 1;

// Font metrics in pixels at the generated render size.
struct FontMetrics {
    int ascent;     // baseline above the cell top
    int descent;    // cell bottom below the baseline
    int x_height;   // lowercase x-band height above the baseline
    int cap_height; // capital height above the baseline
};

// Returns the metrics of the generated font table.
const FontMetrics &font_metrics();

// Returns the glyph for a Unicode code point. Code points without a glyph
// (including malformed UTF-8) map to the '?' glyph.
const FontGlyph &font_get_glyph(uint32_t codepoint);

// Pen adjustment (font pixels at the render size) between the adjacent code
// points `left` and `right`; 0 when the font carries no kerning for the
// pair or a code point lies outside the generated charset. Kerning applies
// within a run of text only — the word wrapper never kerns across a word
// boundary, where the space is arithmetic.
int font_pair_kerning(uint32_t left, uint32_t right);

// Decodes the next UTF-8 sequence in the NUL-terminated string at *p,
// advances *p past it, and returns the code point. Invalid or truncated
// sequences yield U+FFFD and consume one byte.
uint32_t font_decode_utf8(const char *&p);
