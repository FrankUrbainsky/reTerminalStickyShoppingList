#include "recipe_page.h"

#include <cstdio>
#include <cstring>

#include "page.h"

namespace {

// Row geometry of the ingredient page. Deliberately mirrors the shopping
// list so the checkbox feel is identical on both pages; the first row starts
// lower here (y=160 vs the shopping list's y=120) to leave air under the
// title rule.
constexpr int kFirstRowY = 160;
constexpr int kRowHeight = 40;
// Rows that fit between the first row and the bottom of the 800 px page.
constexpr int kVisibleRows = 16;
constexpr int kPageWidth = 480;
constexpr int kMargin = 40;
constexpr int kContentWidth = kPageWidth - 2 * kMargin;

// Draws `text` as a single line, cutting the end off at a codepoint boundary
// and appending "..." when it is wider than the content column. Used for the
// recipe title in the title bar: one line keeps the ingredient rows' fixed
// geometry (the hit test relies on it) intact.
void draw_truncated_line(Canvas &canvas, int x, int y, const char *text,
                         uint8_t scale)
{
    if (text == nullptr) {
        return;
    }
    if (canvas.text_width(text, scale) <= kContentWidth) {
        canvas.draw_text(x, y, text, scale, GrayLevel::Black);
        return;
    }
    char buf[160];
    size_t n = std::strlen(text);
    if (n >= sizeof(buf)) {
        n = sizeof(buf) - 1;
    }
    std::memcpy(buf, text, n);
    buf[n] = '\0';
    const int ellipsis_width = canvas.text_width("...", scale);
    while (n > 0 && canvas.text_width(buf, scale) + ellipsis_width >
                        kContentWidth) {
        // Drop the last codepoint: skip UTF-8 continuation bytes, then the
        // lead byte, so umlauts are never cut mid-sequence.
        while (n > 0 &&
               (static_cast<unsigned char>(buf[n - 1]) & 0xC0) == 0x80) {
            --n;
        }
        if (n == 0) {
            break;
        }
        --n;
        buf[n] = '\0';
    }
    if (n > 0 && n + 4 <= sizeof(buf)) {
        buf[n] = '.';
        buf[n + 1] = '.';
        buf[n + 2] = '.';
        buf[n + 3] = '\0';
    }
    canvas.draw_text(x, y, buf, scale, GrayLevel::Black);
}

// Page 0 of the drill-down: the ingredients as check-off rows, geometry and
// checkbox drawing identical to the shopping list page. The recipe name lives
// in the shared title bar above, so the page body is just the rows.
void render_ingredients_page(Canvas &canvas, const AppState &state)
{
    for (int i = 0; i < state.recipe.ingredient_count && i < kVisibleRows;
         ++i) {
        const int y = kFirstRowY + i * kRowHeight;
        // Checkbox: 20 px outline box, filled 12 px inner square when
        // checked; the text is optically centred on the box.
        canvas.draw_rect(kMargin, y, 20, 20, GrayLevel::Black);
        if (state.recipe.ingredient_checked[i]) {
            canvas.fill_rect(kMargin + 4, y + 4, 12, 12, GrayLevel::Black);
            // Checked-off cooking progress is struck through (unlike the
            // shopping list's done rows, which stay untouched — see
            // shopping_list_page.cpp).
            draw_strikethrough_text(canvas, kMargin + 30, y + 10,
                                    state.recipe.ingredients[i], 2,
                                    GrayLevel::Black);
        } else {
            canvas.draw_text_vcenter(kMargin + 30, y + 10,
                                     state.recipe.ingredients[i], 2,
                                     GrayLevel::Black);
        }
    }
    // Book-style foot counter in the same format as the step pages, starting
    // at 0 ("no step read yet, n to come"). Within the recipe drill-down the
    // foot counter is the position signal, so the shopping list's scroll dots
    // are not drawn here. A recipe entered without instructions shows no
    // counter — the absence is the signal that swiping up goes nowhere.
    if (state.recipe.step_count > 0) {
        char footer[32];
        std::snprintf(footer, sizeof(footer), "Schritt 0/%d",
                      state.recipe.step_count);
        const int footer_x =
            (kPageWidth - canvas.text_width(footer, 2)) / 2;
        canvas.draw_text_vcenter(footer_x, 776, footer, 2,
                                 GrayLevel::Black);
    }
}

// Pages 1..step_count: one recipe step per page — heading (Mealie's
// "summary" field in practice) plus the step text, word-wrapped.
void render_step_page(Canvas &canvas, const AppState &state)
{
    const int step = state.recipe.current_page - 1;
    if (step < 0 || step >= state.recipe.step_count) {
        // Out of range (the app layer clamps, so this should not happen).
        canvas.draw_text(kMargin, 120, "KEINE DATEN", 2, GrayLevel::Black);
        return;
    }
    // Progress rule under the title rule: a 3 px band whose filled part is
    // proportional to the step read. The unfilled track is LightGray — on
    // the 1-bit fast refreshes it collapses to white (the bar reads as a
    // floating black rule), on the 4-level drive it shows as a faint
    // guide line.
    const int filled = static_cast<int>(
        static_cast<long>(kContentWidth) * state.recipe.current_page /
        state.recipe.step_count);
    canvas.fill_rect(kMargin, 94, kContentWidth, 3, GrayLevel::LightGray);
    canvas.fill_rect(kMargin, 94, filled, 3, GrayLevel::Black);

    int y = 120;
    if (state.recipe.step_titles[step][0] != '\0') {
        y = canvas.draw_text_wrapped(kMargin, y, kContentWidth,
                                     state.recipe.step_titles[step], 3,
                                     GrayLevel::Black);
    }
    if (state.recipe.step_texts[step][0] != '\0') {
        canvas.draw_text_wrapped(kMargin, y, kContentWidth,
                                 state.recipe.step_texts[step], 2,
                                 GrayLevel::Black);
    }
    // Book-style page number at the foot of the page.
    char footer[32];
    std::snprintf(footer, sizeof(footer), "Schritt %d/%d",
                  state.recipe.current_page, state.recipe.step_count);
    const int footer_x =
        (kPageWidth - canvas.text_width(footer, 2)) / 2;
    canvas.draw_text_vcenter(footer_x, 776, footer, 2, GrayLevel::Black);
}

}  // namespace

void recipe_page_render(Canvas &canvas, const AppState &state)
{
    canvas.clear(GrayLevel::White);

    // Title bar (book style: 480 x 800 portrait): the recipe's name, kept
    // to one line and cut off with an ellipsis when too wide. Falls back to
    // the generic label while no recipe is loaded.
    if (state.recipe.valid && state.recipe.name[0] != '\0') {
        draw_truncated_line(canvas, kMargin, 24, state.recipe.name, 3);
    } else {
        canvas.draw_text(kMargin, 24, "REZEPT", 3, GrayLevel::Black);
    }
    canvas.draw_line(kMargin, 90, kPageWidth - kMargin, 90, GrayLevel::Black);

    if (!state.recipe.valid) {
        canvas.draw_text(kMargin, 120, "KEINE DATEN", 2, GrayLevel::Black);
        return;
    }
    if (state.recipe.current_page == 0) {
        render_ingredients_page(canvas, state);
    } else {
        render_step_page(canvas, state);
    }
}

int recipe_ingredient_index_at(const AppState &state, int page_y)
{
    if (!state.recipe.valid || state.recipe.current_page != 0) {
        return -1;
    }
    // Hit zones line up exactly with the drawn row bands, the same
    // convention as the shopping list page.
    if (page_y < kFirstRowY) {
        return -1;
    }
    const int index = (page_y - kFirstRowY) / kRowHeight;
    if (index >= kVisibleRows || index >= state.recipe.ingredient_count) {
        return -1;
    }
    return index;
}