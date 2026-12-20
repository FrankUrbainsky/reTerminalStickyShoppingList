#include "meal_plan_page.h"

#include <cstdio>
#include <cstring>

#include "app_data.h"
#include "font.h"
#include "page.h"

namespace {

constexpr int kTitleY = 24;
constexpr int kArrowY = 110;
constexpr int kFirstEntryY = 210;
constexpr int kPageWidth = 480;
constexpr int kMargin = 40;
constexpr int kContentWidth = kPageWidth - 2 * kMargin;
// Entries are drawn while the block starts above this line, keeping a bottom
// margin on the 800 px page.
constexpr int kContentBottom = 750;
// Vertical gap between two meal blocks (category heading + recipe lines).
constexpr int kBlockGap = 24;

// Vertical extents of the drawn entry blocks, recorded by the renderer and
// read by meal_plan_hit_test. A tap can only arrive after the visible content
// has been rendered, so the bands always describe what is on screen. The
// data layer caps a meal-plan day at kCacheEntriesPerDay (6) entries, so 8
// bands are ample.
constexpr int kMaxEntryBands = 8;
int s_entry_band_tops[kMaxEntryBands];
int s_entry_band_bottoms[kMaxEntryBands];
int s_entry_band_count = 0;

// Uppercases ASCII letters and the Latin-1 umlauts so category labels read
// like headings, matching the page title's style. ß has no upper-case form
// in the embedded font, so it is left as-is.
void to_heading_case(const char *in, char *out, size_t out_size)
{
    size_t j = 0;
    const char *p = in;
    while (*p != '\0' && j + 4 < out_size) {
        const char *next = p;
        uint32_t codepoint = font_decode_utf8(next);
        p = next;
        if (codepoint >= 'a' && codepoint <= 'z') {
            codepoint -= 'a' - 'A';
        } else if (codepoint == 0xE4 || codepoint == 0xF6 ||
                   codepoint == 0xFC) {
            codepoint -= 0x20;  // ä ö ü -> Ä Ö Ü
        }
        if (codepoint < 0x80) {
            out[j++] = static_cast<char>(codepoint);
        } else if (codepoint < 0x800) {
            out[j++] = static_cast<char>(0xC0 | (codepoint >> 6));
            out[j++] = static_cast<char>(0x80 | (codepoint & 0x3F));
        } else {
            out[j++] = static_cast<char>(0xE0 | (codepoint >> 12));
            out[j++] = static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
            out[j++] = static_cast<char>(0x80 | (codepoint & 0x3F));
        }
    }
    out[j] = '\0';
}

}  // namespace

void meal_plan_page_render(Canvas &canvas, const AppState &state)
{
    canvas.clear(GrayLevel::White);
    // The bands below describe exactly what gets drawn on this render; a tap
    // on anything else (including a previous day's layout) misses.
    s_entry_band_count = 0;

    // Title bar (book style: 480 x 800 portrait)
    canvas.draw_text(kMargin, kTitleY, "ESSENSPLAN", 3, GrayLevel::Black);
    canvas.draw_line(kMargin, 90, kPageWidth - kMargin, 90, GrayLevel::Black);

    // Day navigation: arrows at the screen edges, German date between them.
    canvas.draw_text(kMargin, kArrowY, "<", 4, GrayLevel::Black);
    canvas.draw_text(kPageWidth - 80, kArrowY, ">", 4, GrayLevel::Black);
    if (state.meal_plan.date[0] != '\0') {
        char german_date[32];
        format_date_german(state.meal_plan.date, german_date,
                           sizeof(german_date));
        // Scale 2 keeps every weekday clear of the arrow glyphs — the widest,
        // "Donnerstag, 18.12.", measures ~252 px against a ~336 px gap. The
        // date's x-height band is centred on the arrows' ink so the row sits
        // on one optical line.
        const FontGlyph &arrow = font_get_glyph(static_cast<uint32_t>('<'));
        const int arrow_center_y =
            kArrowY + (arrow.dy + arrow.height / 2) * 4;
        const int x = (kPageWidth - canvas.text_width(german_date, 2)) / 2;
        canvas.draw_text_vcenter(x, arrow_center_y, german_date, 2,
                                 GrayLevel::Black);
    }

    if (!state.meal_plan.valid) {
        canvas.draw_text(kMargin, kFirstEntryY, "KEINE DATEN", 2,
                         GrayLevel::Black);
    } else if (state.meal_plan.entry_count == 0) {
        canvas.draw_text(kMargin, kFirstEntryY, "Nichts geplant", 2,
                         GrayLevel::Black);
    } else {
        // Each entry: the category as an upper-case heading (scale 3), the
        // recipe name word-wrapped beneath it (scale 2). Block height is
        // dynamic so long recipe names get as many lines as they need.
        int y = kFirstEntryY;
        for (int i = 0; i < state.meal_plan.entry_count &&
                      y < kContentBottom; ++i) {
            const MealPlanEntry &entry = state.meal_plan.entries[i];
            if (i > 0) {
                // Hairline in the gap above this block: a ruled-list feel
                // between the meal entries. It sits 12 px above the block's
                // hit band, so taps on it simply miss (MealPlanHit::None).
                canvas.draw_line(kMargin, y - kBlockGap / 2,
                                 kPageWidth - kMargin - 1, y - kBlockGap / 2,
                                 GrayLevel::Black);
            }
            const int band = s_entry_band_count;
            if (band < kMaxEntryBands) {
                s_entry_band_tops[band] = y;
            }
            if (entry.category[0] != '\0') {
                char heading[128];
                to_heading_case(entry.category, heading, sizeof(heading));
                y = canvas.draw_text_wrapped(kMargin, y, kContentWidth,
                                             heading, 3, GrayLevel::Black);
            }
            if (entry.recipe_name[0] != '\0') {
                y = canvas.draw_text_wrapped(kMargin, y, kContentWidth,
                                             entry.recipe_name, 2,
                                             GrayLevel::Black);
            }
            y += kBlockGap;
            if (band < kMaxEntryBands) {
                s_entry_band_bottoms[band] = y;
                ++s_entry_band_count;
            }
        }
    }

}

MealPlanHit meal_plan_hit_test(int page_x, int page_y, int &entry_index)
{
    entry_index = -1;
    // Generous tap zones in the header band. The touch overlay's X axis runs
    // opposite to the physical page direction (mirrored mount — the same
    // effect made the original swipe mapping feel backwards): a tap on the
    // physically left half reports page_x above the midpoint. Map it back so
    // the "<" arrow steps to the previous day and ">" to the next, matching
    // the glyphs.
    if (page_y >= 60 && page_y < 200) {
        if (page_x > kPageWidth / 2) {
            return MealPlanHit::PreviousDay;
        }
        return MealPlanHit::NextDay;
    }
    // Entry blocks: the bands recorded by the last render. A tap inside a
    // block opens that entry's recipe (the app layer decides whether the
    // entry actually has one).
    for (int i = 0; i < s_entry_band_count; ++i) {
        if (page_y >= s_entry_band_tops[i] &&
            page_y < s_entry_band_bottoms[i]) {
            entry_index = i;
            return MealPlanHit::Entry;
        }
    }
    return MealPlanHit::None;
}