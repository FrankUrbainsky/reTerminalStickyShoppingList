#include "font.h"

#include <cstddef>

#include "font_data.h"
#include "font_kern_data.h"

namespace {

constexpr size_t kGlyphCount =
    sizeof(kFontGlyphTable) / sizeof(kFontGlyphTable[0]);

// Blank glyph used when even '?' is unavailable (cannot happen with the
// generated table, but keeps the fallback total).
constexpr FontGlyph kBlankGlyph = {0, 0, 0, 0, 0, 0, nullptr};

// Binary search over the code-point-sorted generated table. Returns nullptr
// when the code point has no glyph.
const FontGlyph *find_glyph(uint32_t codepoint)
{
    size_t lo = 0;
    size_t hi = kGlyphCount;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (kFontGlyphTable[mid].codepoint < codepoint) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < kGlyphCount && kFontGlyphTable[lo].codepoint == codepoint) {
        return &kFontGlyphTable[lo];
    }
    return nullptr;
}

}  // namespace

const FontMetrics &font_metrics()
{
    static constexpr FontMetrics kMetrics = {
        kFontAscent, kFontDescent, kFontXHeight, kFontCapHeight};
    return kMetrics;
}

const FontGlyph &font_get_glyph(uint32_t codepoint)
{
    const FontGlyph *glyph = find_glyph(codepoint);
    if (glyph != nullptr) {
        return *glyph;
    }
    // Unknown code points (including malformed UTF-8) render as '?'.
    glyph = find_glyph('?');
    return glyph != nullptr ? *glyph : kBlankGlyph;
}

int font_pair_kerning(uint32_t left, uint32_t right)
{
    // Binary search over the (left, right)-sorted generated table:
    // log2(kKernPairCount) compares per glyph step — negligible next to
    // the per-pixel fill work the renderer does for each glyph.
    size_t lo = 0;
    size_t hi = kKernPairCount;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const KernPair &pair = kKernPairs[mid];
        if (pair.left < left || (pair.left == left && pair.right < right)) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < kKernPairCount && kKernPairs[lo].left == left &&
        kKernPairs[lo].right == right) {
        return kKernPairs[lo].delta;
    }
    return 0;
}

uint32_t font_decode_utf8(const char *&p)
{
    const auto *s = reinterpret_cast<const unsigned char *>(p);
    const unsigned char lead = s[0];
    uint32_t codepoint;
    size_t extra;

    if (lead < 0x80) {
        codepoint = lead;
        extra = 0;
    } else if ((lead & 0xE0) == 0xC0) {
        codepoint = lead & 0x1FU;
        extra = 1;
    } else if ((lead & 0xF0) == 0xE0) {
        codepoint = lead & 0x0FU;
        extra = 2;
    } else if ((lead & 0xF8) == 0xF0) {
        codepoint = lead & 0x07U;
        extra = 3;
    } else {
        // Invalid lead byte (continuation byte or 0xF8+): skip one byte.
        p += 1;
        return 0xFFFD;
    }

    for (size_t i = 1; i <= extra; ++i) {
        const unsigned char cont = s[i];
        if ((cont & 0xC0) != 0x80) {
            // Truncated or malformed sequence: resync after the lead byte.
            p += 1;
            return 0xFFFD;
        }
        codepoint = (codepoint << 6) | (cont & 0x3FU);
    }

    p += extra + 1;
    // Reject surrogates and out-of-range values; they map to the fallback.
    if (codepoint >= 0xD800 && codepoint <= 0xDFFF) {
        return 0xFFFD;
    }
    if (codepoint > 0x10FFFF) {
        return 0xFFFD;
    }
    return codepoint;
}
