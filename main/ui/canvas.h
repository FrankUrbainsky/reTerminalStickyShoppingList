#pragma once

#include <cstddef>
#include <cstdint>

enum class GrayLevel : uint8_t {
    Black = 0,
    DarkGray = 1,
    LightGray = 2,
    White = 3,
};

class Canvas {
public:
    // Caller owns the buffer. A complete frame needs ceil(width / 4) * height
    // bytes; pixels outside the supplied capacity are safely ignored.
    Canvas(uint16_t width, uint16_t height, uint8_t *buffer, size_t buffer_size);

    uint16_t width() const { return width_; }
    uint16_t height() const { return height_; }
    size_t stride() const { return stride_; }
    uint8_t *data() { return buffer_; }
    const uint8_t *data() const { return buffer_; }

    void clear(GrayLevel color = GrayLevel::White);
    void draw_pixel(int x, int y, GrayLevel color = GrayLevel::Black);
    void draw_line(int x0, int y0, int x1, int y1,
                   GrayLevel color = GrayLevel::Black);
    void draw_rect(int x, int y, int width, int height,
                   GrayLevel color = GrayLevel::Black);
    void fill_rect(int x, int y, int width, int height, GrayLevel color);
    void draw_text(int x, int y, const char *text, uint8_t scale = 1,
                   GrayLevel color = GrayLevel::Black);
    // Pen width of `text` at the given scale, measured with the font's real
    // glyph advances plus the inter-glyph spacing.
    int text_width(const char *text, uint8_t scale) const;
    // Draws text so the visual centre of the lowercase x-height band sits at
    // center_y — use this to align text beside checkboxes or other boxes.
    void draw_text_vcenter(int x, int center_y, const char *text,
                           uint8_t scale = 1,
                           GrayLevel color = GrayLevel::Black);
    // Draws `text` word-wrapped so no line exceeds max_width pixels, measured
    // with the font's real glyph advances; a word wider than max_width breaks
    // hard at the character level. Returns the y just below the last drawn
    // line, ready for the next block.
    int draw_text_wrapped(int x, int y, int max_width, const char *text,
                          uint8_t scale = 1,
                          GrayLevel color = GrayLevel::Black);
    // Number of display lines draw_text_wrapped would place for `text`
    // wrapped to max_width — the measurement-only twin, sharing the same
    // advance computation so the two can never disagree. Use it to size a
    // container (frame, sheet) around wrapped text before drawing it.
    int count_wrapped_lines(const char *text, int max_width,
                            uint8_t scale = 1) const;
    // Blits a 1 bpp bitmap (MSB-first, row-major, set bit = ink) at
    // (x, y). `width` must be a multiple of 8 so rows are byte-aligned;
    // `bits` holds width * height / 8 bytes. Runs of ink become
    // fill_rects, so sparse icons stay fast.
    void draw_bitmap_1bpp(int x, int y, int width, int height,
                          const uint8_t *bits,
                          GrayLevel color = GrayLevel::Black);

private:
    // Rasterizes the code points in the half-open range [begin, end) with the
    // pen starting at (x, y); the shared drawing core behind draw_text().
    void draw_text_span(int x, int y, const char *begin, const char *end,
                        uint8_t scale, GrayLevel color);

    uint16_t width_;
    uint16_t height_;
    size_t stride_;
    uint8_t *buffer_;
    size_t buffer_size_;
};
