#include "canvas.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "font.h"

namespace {

// Maps a glyph's anti-aliased coverage onto the display's four gray levels:
// `base` is the full-ink level, fainter coverage steps toward White. The
// caller guarantees coverage >= 32 (fainter pixels are skipped entirely).
GrayLevel aa_level(GrayLevel base, uint8_t coverage)
{
    int level = static_cast<int>(base);
    if (coverage < 192) {
        ++level;
    }
    if (coverage < 96) {
        ++level;
    }
    return static_cast<GrayLevel>(level > 3 ? 3 : level);
}

// Pen advance for the step from one code point to the next, in screen px:
// glyph advance plus uniform spacing, plus the font's kerning for the pair.
// `left` is the code point being stepped from; pass 0 for the first code
// point of a run (code point 0 never occurs in decoded text, so it is a
// safe "no pair" sentinel). Every advance computation in this file funnels
// through here, so measurement and drawing cannot diverge.
int pen_step(uint32_t left, uint32_t right, int scale)
{
    int step = static_cast<int>(font_get_glyph(right).advance) + kFontSpacing;
    if (left != 0) {
        step += font_pair_kerning(left, right);
    }
    return step * scale;
}

}  // namespace

Canvas::Canvas(uint16_t width, uint16_t height, uint8_t *buffer, size_t buffer_size)
    : width_(width),
      height_(height),
      stride_((width + 3U) / 4U),
      buffer_(buffer),
      buffer_size_(buffer_size)
{
}

void Canvas::clear(GrayLevel color)
{
    const uint8_t value = static_cast<uint8_t>(color) & 0x03U;
    const uint8_t packed = static_cast<uint8_t>(value * 0x55U);
    if (buffer_ != nullptr) {
        std::memset(buffer_, packed, buffer_size_);
    }
}

void Canvas::draw_pixel(int x, int y, GrayLevel color)
{
    if (buffer_ == nullptr || x < 0 || y < 0 || x >= width_ || y >= height_) {
        return;
    }

    const size_t index = static_cast<size_t>(y) * stride_ + static_cast<size_t>(x) / 4U;
    if (index >= buffer_size_) {
        return;
    }
    const uint8_t shift = static_cast<uint8_t>((3 - (x & 0x03)) * 2);
    const uint8_t mask = static_cast<uint8_t>(0x03U << shift);
    const uint8_t value = static_cast<uint8_t>(color) << shift;
    buffer_[index] = static_cast<uint8_t>((buffer_[index] & ~mask) | value);
}

void Canvas::draw_line(int x0, int y0, int x1, int y1, GrayLevel color)
{
    const int dx = std::abs(x1 - x0);
    const int step_x = x0 < x1 ? 1 : -1;
    const int dy = -std::abs(y1 - y0);
    const int step_y = y0 < y1 ? 1 : -1;
    int error = dx + dy;

    while (true) {
        draw_pixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        const int twice_error = 2 * error;
        if (twice_error >= dy) {
            error += dy;
            x0 += step_x;
        }
        if (twice_error <= dx) {
            error += dx;
            y0 += step_y;
        }
    }
}

void Canvas::draw_rect(int x, int y, int width, int height, GrayLevel color)
{
    if (width <= 0 || height <= 0) {
        return;
    }
    draw_line(x, y, x + width - 1, y, color);
    draw_line(x, y + height - 1, x + width - 1, y + height - 1, color);
    draw_line(x, y, x, y + height - 1, color);
    draw_line(x + width - 1, y, x + width - 1, y + height - 1, color);
}

void Canvas::fill_rect(int x, int y, int width, int height, GrayLevel color)
{
    if (width <= 0 || height <= 0) {
        return;
    }

    const int start_x = std::max(0, x);
    const int start_y = std::max(0, y);
    const int end_x = std::min<int>(width_, x + width);
    const int end_y = std::min<int>(height_, y + height);
    for (int row = start_y; row < end_y; ++row) {
        for (int column = start_x; column < end_x; ++column) {
            draw_pixel(column, row, color);
        }
    }
}

void Canvas::draw_text_span(int x, int y, const char *begin, const char *end,
                            uint8_t scale, GrayLevel color)
{
    if (begin == nullptr || end == nullptr || begin > end || scale == 0) {
        return;
    }

    int cursor_x = x;
    const char *p = begin;
    uint32_t prev_codepoint = 0;
    while (p < end) {
        const uint32_t codepoint = font_decode_utf8(p);
        const FontGlyph &glyph = font_get_glyph(codepoint);
        for (uint8_t row = 0; row < glyph.height; ++row) {
            for (uint8_t col = 0; col < glyph.width; ++col) {
                const uint8_t coverage = glyph.rows[row * glyph.width + col];
                if (coverage < 32U) {
                    continue;  // too faint to show on a 4-gray panel
                }
                fill_rect(cursor_x + (glyph.dx + col) * scale,
                          y + (glyph.dy + row) * scale,
                          scale,
                          scale,
                          aa_level(color, coverage));
            }
        }
        cursor_x += pen_step(prev_codepoint, codepoint, scale);
        prev_codepoint = codepoint;
    }
}

void Canvas::draw_text(int x, int y, const char *text, uint8_t scale, GrayLevel color)
{
    if (text == nullptr) {
        return;
    }
    draw_text_span(x, y, text, text + std::strlen(text), scale, color);
}

int Canvas::text_width(const char *text, uint8_t scale) const
{
    if (text == nullptr || scale == 0) {
        return 0;
    }
    int width = 0;
    const char *p = text;
    uint32_t prev_codepoint = 0;
    while (*p != '\0') {
        const uint32_t codepoint = font_decode_utf8(p);
        width += pen_step(prev_codepoint, codepoint, static_cast<int>(scale));
        prev_codepoint = codepoint;
    }
    return width;
}

int Canvas::draw_text_wrapped(int x, int y, int max_width, const char *text,
                              uint8_t scale, GrayLevel color)
{
    if (text == nullptr) {
        return y;
    }
    const int s = static_cast<int>(scale);
    if (s <= 0 || max_width <= 0) {
        draw_text(x, y, text, scale, color);
        return y;  // degenerate request: single-line fallback, no pitch info
    }
    const FontMetrics &metrics = font_metrics();
    const int line_pitch = (metrics.ascent + metrics.descent) * s;
    const int space_width = text_width(" ", scale);

    int cursor_x = x;       // pen position for the next word on this line
    bool line_empty = true;  // no word drawn on the current line yet
    bool drew_any = false;   // at least one line of ink was placed
    const char *p = text;
    while (*p != '\0') {
        // Skip whitespace between words (space, tab, newline, ...). Anything
        // <= 0x20 is a separator; UTF-8 lead and continuation bytes are not.
        while (*p != '\0' && static_cast<unsigned char>(*p) <= 0x20U) {
            const char *next = p;
            font_decode_utf8(next);
            p = next;
        }
        if (*p == '\0') {
            break;
        }

        // Measure the word that follows: sum of its pen advances.
        const char *word_start = p;
        const char *word_end = p;
        int word_width = 0;
        uint32_t prev_codepoint = 0;
        while (*p != '\0' && static_cast<unsigned char>(*p) > 0x20U) {
            const char *next = p;
            const uint32_t codepoint = font_decode_utf8(next);
            p = next;
            word_width += pen_step(prev_codepoint, codepoint, s);
            prev_codepoint = codepoint;
            word_end = next;
        }

        if (!line_empty &&
            cursor_x + space_width + word_width > x + max_width) {
            y += line_pitch;  // this word starts a new line
            cursor_x = x;
            line_empty = true;
        }
        if (!line_empty) {
            cursor_x += space_width;
        }
        line_empty = false;

        if (word_width <= max_width) {
            draw_text_span(cursor_x, y, word_start, word_end, scale, color);
            cursor_x += word_width;
            drew_any = true;
        } else {
            // The word is wider than the whole line: break it at the character
            // level, one chunk per line.
            const char *chunk_start = word_start;
            int chunk_width = 0;
            const char *q = word_start;
            uint32_t prev_codepoint = 0;
            while (q < word_end) {
                const char *next = q;
                const uint32_t codepoint = font_decode_utf8(next);
                const int glyph_width = pen_step(prev_codepoint, codepoint, s);
                if (chunk_width + glyph_width > max_width && q > chunk_start) {
                    draw_text_span(x, y, chunk_start, q, scale, color);
                    y += line_pitch;
                    chunk_start = q;
                    chunk_width = 0;
                    prev_codepoint = 0;  // fresh line: first glyph has no pair
                }
                chunk_width += glyph_width;
                prev_codepoint = codepoint;
                q = next;
            }
            if (q > chunk_start) {
                draw_text_span(x, y, chunk_start, q, scale, color);
            }
            cursor_x = x;
            line_empty = true;  // the next word starts on a fresh line
            drew_any = true;
        }
    }
    return drew_any ? y + line_pitch : y;
}

int Canvas::count_wrapped_lines(const char *text, int max_width,
                                uint8_t scale) const
{
    // Degenerate requests mirror draw_text_wrapped's fallbacks exactly:
    // nullptr/empty draws nothing (0 lines), a non-positive scale or width
    // draws the whole string on one overlong line (1 line).
    if (text == nullptr || *text == '\0') {
        return 0;
    }
    const int s = static_cast<int>(scale);
    if (s <= 0 || max_width <= 0) {
        return 1;
    }
    const int space_width = text_width(" ", scale);

    int lines = 0;       // line breaks so far; the final line is unclosed
    int line_width = 0;  // pen advance consumed on the current line (relative)
    bool line_empty = true;  // no word placed on the current line yet
    bool drew_any = false;
    const char *p = text;
    while (*p != '\0') {
        // Skip whitespace between words, decoding each separator the same way
        // draw_text_wrapped does.
        while (*p != '\0' && static_cast<unsigned char>(*p) <= 0x20U) {
            const char *next = p;
            font_decode_utf8(next);
            p = next;
        }
        if (*p == '\0') {
            break;
        }

        // Measure the word exactly as draw_text_wrapped sums its advances,
        // then advance p past it — the drawing loop's word loop advances p
        // itself, and forgetting that here spins this function forever.
        const char *word_start = p;
        const char *word_end = p;
        int word_width = 0;
        uint32_t prev_codepoint = 0;
        while (*word_end != '\0' &&
               static_cast<unsigned char>(*word_end) > 0x20U) {
            const char *next = word_end;
            const uint32_t codepoint = font_decode_utf8(next);
            word_width += pen_step(prev_codepoint, codepoint, s);
            prev_codepoint = codepoint;
            word_end = next;
        }
        p = word_end;

        if (!line_empty &&
            line_width + space_width + word_width > max_width) {
            ++lines;  // the word starts a new line
            line_width = 0;
            line_empty = true;
        }
        if (!line_empty) {
            line_width += space_width;
        }
        line_empty = false;
        drew_any = true;

        if (word_width <= max_width) {
            line_width += word_width;
        } else {
            // The word is wider than the whole line: draw_text_wrapped breaks
            // it at the character level, one chunk per line. Count the chunks
            // with the same condition the drawing loop uses.
            int chunk_width = 0;
            uint32_t prev_codepoint = 0;
            const char *chunk_start = word_start;
            const char *q = word_start;
            while (q < word_end) {
                const char *next = q;
                const uint32_t codepoint = font_decode_utf8(next);
                const int glyph_width =
                    pen_step(prev_codepoint, codepoint, s);
                if (chunk_width + glyph_width > max_width &&
                    q > chunk_start) {
                    ++lines;  // next chunk lands on the next line
                    chunk_start = q;
                    chunk_width = 0;
                    prev_codepoint = 0;  // fresh line: first glyph has no pair
                }
                chunk_width += glyph_width;
                prev_codepoint = codepoint;
                q = next;
            }
            line_width = 0;   // the drawing loop resets the pen to x
            line_empty = true;  // the next word starts on a fresh line
        }
    }
    return drew_any ? lines + 1 : 0;
}

void Canvas::draw_bitmap_1bpp(int x, int y, int width, int height,
                              const uint8_t *bits, GrayLevel color)
{
    if (bits == nullptr || width <= 0 || height <= 0 ||
        (width % 8) != 0) {
        return;  // degenerate request: nothing to blit
    }
    // Run-length blit: each horizontal run of ink becomes one fill_rect,
    // so sparse icons cost a handful of rects per row instead of width
    // draw_pixel calls.
    for (int row = 0; row < height; ++row) {
        // row_bits already skips to the row's first byte; indexing it with
        // the row-relative column must NOT add the row offset again.
        const uint8_t *row_bits = bits + (static_cast<size_t>(row) * width) / 8;
        int col = 0;
        while (col < width) {
            const bool inked = (row_bits[col / 8] >> (7 - (col % 8))) & 1u;
            if (!inked) {
                ++col;
                continue;
            }
            int run = 1;
            while (col + run < width) {
                const int next = col + run;
                if (!((row_bits[next / 8] >> (7 - (next % 8))) & 1u)) {
                    break;
                }
                ++run;
            }
            fill_rect(x + col, y + row, run, 1, color);
            col += run;
        }
    }
}

void Canvas::draw_text_vcenter(int x, int center_y, const char *text,
                               uint8_t scale, GrayLevel color)
{
    // draw_text() places the text cell top at its y argument; the baseline
    // sits ascent * scale below it and the x-height band extends x_height *
    // scale above the baseline. Choose the cell top so the band's centre
    // lands exactly on center_y:
    //   baseline = center_y + x_height * scale / 2
    //   cell_top = baseline - ascent * scale
    const FontMetrics &metrics = font_metrics();
    const int cell_top =
        center_y - (metrics.ascent * 2 - metrics.x_height) *
                       static_cast<int>(scale) /
                       2;
    draw_text(x, cell_top, text, scale, color);
}
