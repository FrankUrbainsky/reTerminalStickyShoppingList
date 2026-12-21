#include "ai_voice_page.h"

#include <cstdio>
#include <cstring>

#include "mic_icon_data.h"
#include "page.h"

namespace {

// Title bar shared with the other pages (book style: 480 x 800 portrait).
void draw_title_bar(Canvas &canvas)
{
    canvas.draw_text(40, 24, "KI-SPRACHE", 3, GrayLevel::Black);
    canvas.draw_line(40, 90, 440, 90, GrayLevel::Black);
}

// Draws `text` horizontally centred at the given y.
void draw_centered(Canvas &canvas, int y, const char *text, uint8_t scale)
{
    const int width = canvas.text_width(text, scale);
    canvas.draw_text((canvas.width() - static_cast<uint16_t>(width)) / 2, y,
                    text, scale, GrayLevel::Black);
}

// Copies at most `max_bytes` bytes of s into out (cutting at a UTF-8
// character boundary) and appends an ellipsis when something was cut.
// Used for the "what you said" footer, which only gets a few lines.
void truncate_for_footer(char *out, size_t max_bytes, const char *s)
{
    const size_t len = strlen(s);
    if (len <= max_bytes) {
        memcpy(out, s, len + 1);
        return;
    }
    size_t cut = max_bytes - 3;  // room for the ellipsis
    while (cut > 0 &&
           (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) {
        --cut;  // skip UTF-8 continuation bytes
    }
    memcpy(out, s, cut);
    memcpy(out + cut, "…", 4);  // U+2026 HORIZONTAL ELLIPSIS
}

// Footer scratch for the truncated transcription.
char s_footer_text[96];

}  // namespace

void ai_voice_page_render(Canvas &canvas, const AppState &state)
{
    canvas.clear(GrayLevel::White);
    const AiVoiceData &ai = state.ai_voice;

    switch (ai.status) {
    case AiVoiceStatus::Recording: {
        // Full-screen capture view while the button is held: the prompt,
        // the rasterized microphone icon (scripts/gen_mic_icon.py), and
        // the release hint.
        draw_centered(canvas, 110, "Wie kann ich helfen?", 3);
        canvas.draw_bitmap_1bpp((canvas.width() - kMicIconWidth) / 2, 210,
                                kMicIconWidth, kMicIconHeight,
                                kMicIconBitmap, GrayLevel::Black);
        draw_centered(canvas, 520, "NAHME AUF …", 3);
        draw_centered(canvas, 640, "TASTE LOSLASSEN ZUM SENDEN", 2);
        break;
    }
    case AiVoiceStatus::Processing: {
        draw_title_bar(canvas);
        draw_centered(canvas, 340, "ANTWORT WIRD", 3);
        draw_centered(canvas, 400, "ERSTELLT …", 3);
        break;
    }
    case AiVoiceStatus::Ready: {
        draw_title_bar(canvas);
        const int next_y = canvas.draw_text_wrapped(
            40, 130, 400, ai.response, 2, GrayLevel::Black);
        // The "what you said" footer only fits when the answer is short.
        if (next_y <= 620 && ai.transcription[0] != '\0') {
            truncate_for_footer(s_footer_text, sizeof(s_footer_text),
                                ai.transcription);
            canvas.draw_line(40, 650, 440, 650, GrayLevel::Black);
            canvas.draw_text(40, 670, "DU SAGTEST:", 2, GrayLevel::Black);
            canvas.draw_text_wrapped(40, 706, 400, s_footer_text, 2,
                                     GrayLevel::Black);
        }
        break;
    }
    case AiVoiceStatus::Error: {
        draw_title_bar(canvas);
        canvas.draw_text(40, 140, "FEHLER", 3, GrayLevel::Black);
        const char *detail = "VERARBEITUNG FEHLGESCHLAGEN";
        if (ai.error == ESP_ERR_INVALID_SIZE) {
            detail = "AUFNAHME ZU KURZ — BITTE LÄNGER SPRECHEN";
        } else if (ai.error == ESP_ERR_INVALID_RESPONSE) {
            detail = "NICHTS VERSTANDEN — BITTE DEUTLICHER SPRECHEN";
        }
        canvas.draw_text_wrapped(40, 220, 400, detail, 2, GrayLevel::Black);
        canvas.draw_text(40, 700, "LONG-PRESS FÜR NEUER VERSUCH", 2,
                        GrayLevel::Black);
        break;
    }
    case AiVoiceStatus::Idle: {
        // Should not be visible (the page is only entered together with a
        // Recording/Error status); keep a sane hint screen as fallback.
        draw_title_bar(canvas);
        canvas.draw_text_wrapped(40, 300, 400,
                                 "OK-TASTE LONG-PRESS FÜR SPRACHSTEUERUNG",
                                 2, GrayLevel::Black);
        break;
    }
    }
}