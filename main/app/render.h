#pragma once

#include "app_state.h"
#include "canvas.h"

// Renders the current page into the canvas framebuffer.
void render_current_page(Canvas &canvas, const AppState &state);
