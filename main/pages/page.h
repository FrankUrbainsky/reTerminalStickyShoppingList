#pragma once

#include "app_state.h"
#include "canvas.h"

// Renders the current page into the canvas framebuffer.
void render_current_page(Canvas &canvas, const AppState &state);

// Shopping-list-style position markers: three centred solid dots on the
// given side(s) when content continues beyond the visible window (top:
// above the first visible row, bottom: below the last). Drawn as blocks,
// not text: the font's period glyph is a 1x2 px speck and its dy offset
// makes draw_text's y argument misleading for markers.
void draw_scroll_dots(Canvas &canvas, bool top, bool bottom);

// Draws `text` optically centred on center_y (the same alignment as
// draw_text_vcenter) with a 1 px strike-through across the middle of its
// x-height band — the classic "done" mark for check-off rows. The strike
// uses the text's own ink: on the 1-bit fast refreshes the row reads as
// struck-through black-on-white, and on the 4-level drive the whole row
// recedes together when a dimmed ink is passed.
void draw_strikethrough_text(Canvas &canvas, int x, int center_y,
                             const char *text, uint8_t scale,
                             GrayLevel color);
