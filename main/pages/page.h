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
