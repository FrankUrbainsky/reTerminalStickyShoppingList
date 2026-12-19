#include "ai_voice_page.h"

#include <cstdio>

#include "page.h"

void ai_voice_page_render(Canvas &canvas, const AppState &state)
{
    canvas.clear(GrayLevel::White);

    // Title bar (book style: 480 x 800 portrait)
    canvas.draw_text(40, 24, "KI-SPRACHE", 3, GrayLevel::Black);
    canvas.draw_line(40, 90, 440, 90, GrayLevel::Black);

    // Placeholder for AI voice response
    canvas.draw_text(40, 120, "KI-SPRACHE", 2, GrayLevel::Black);
    canvas.draw_text(40, 160, "KI-Taste drücken zum Aufnehmen", 2, GrayLevel::Black);

}
