#include "homebox_page.h"

#include <cstdio>
#include <cstring>

#include "font.h"
#include "page.h"

namespace {

constexpr int kPageWidth = 480;
constexpr int kMargin = 40;
constexpr int kContentWidth = kPageWidth - 2 * kMargin;

// True when the entity id appears in the AI search's matched-id set.
bool is_search_match(const HomeboxData &hb, const char *entity_id)
{
    for (int k = 0; k < hb.search_id_count; ++k) {
        if (strcmp(hb.search_ids[k], entity_id) == 0) {
            return true;
        }
    }
    return false;
}

// --- Overview geometry -------------------------------------------------
// Container rows start below the subtitle band; the row height is generous
// (56 px) because the overview has few rows and every one is a tap target.
constexpr int kOverviewFirstRowY = 170;
constexpr int kOverviewRowHeight = 56;

// --- Item-view geometry ------------------------------------------------
// Going back from the item view is a horizontal left-to-right swipe (see
// sticky_touch.cpp), so there is no back band: the rows start right below
// the title rule and use the freed space.
constexpr int kItemFirstRowY = 100;
constexpr int kItemRowHeight = 44;
constexpr int kVisibleItemRows = 15;  // 100 + 15*44 = 760 <= 800
// Item-row columns: without the inline action buttons the name spans
// [40, 380) and the quantity is right-aligned ending at x=440.
constexpr int kNameRightEdge = 380;
constexpr int kQtyRightEdge = kPageWidth - kMargin;

// --- Action-overlay geometry ----------------------------------------------
// Tapping an item row opens this overlay: the item's FULL name, word-wrapped
// on top, then the three stacked full-width action bands (primary action,
// companion action, Abbrechen). Tapping a band executes its action
// immediately. Bands are full-width Y bands: the hit test ignores X entirely,
// and their Y extents are fixed constants — only the frame's TOP edge moves,
// growing upward to fit however many lines the name wraps to (clamped at
// kOverlayMinTop so the page title stays visible).
constexpr int kOverlayX = 40;
constexpr int kOverlayW = 400;
constexpr int kOverlayNamePadX = 20;     // inner side padding of the name
constexpr int kOverlayNamePadY = 20;     // padding above/below the name block
constexpr int kOverlayNameMaxLines = 5;  // cap for pathological names
constexpr int kOverlayMinTop = 100;       // frame never climbs above the title rule (y=90)
constexpr int kOverlayBand1Top = 348;
constexpr int kOverlayBand1Bottom = 412;
constexpr int kOverlayBand2Top = 412;
constexpr int kOverlayBand2Bottom = 476;
constexpr int kOverlayBand3Top = 476;
constexpr int kOverlayBand3Bottom = 540;

// --- Stock-confirm sheet geometry ----------------------------------------
// When a voice add_to_list action found the article in the kitchen, the
// item view stays on screen (matched rows highlighted, like a search
// call) and this bottom sheet asks whether to add it to the shopping
// list anyway. The sheet is full width (480 px) so the article's name
// gets the widest possible line: the name sits on its own line, cut
// codepoint-safely with an ellipsis, so no name length can ever overflow
// into the buttons; the fixed question wraps below it. The bands are
// full-width Y bands like the action overlay's — the hit test routes
// every tap through them while the sheet is open. The highlighted rows
// above stay visible; the search action scrolls the first match to the
// middle of the window.
constexpr int kStockSheetTop = 520;
constexpr int kStockSheetPad = 20;          // left/right text padding
constexpr int kStockQuestionTop = 528;      // name line's top edge
constexpr int kStockJaTop = 664;
constexpr int kStockJaBottom = 732;
constexpr int kStockNeinTop = 732;
constexpr int kStockNeinBottom = 800;
// Text budget: at scale 2 the line pitch is 40 px, and the gap between
// kStockQuestionTop and kStockJaTop (136 px) holds the name line plus
// the wrapped question (two lines) with a little slack.

// Truncates `text` to at most max_width pixels at the given scale, cutting
// the end off at a codepoint boundary and appending "..." when cut. The
// string-level sibling of recipe_page's drawing helper; the hit tests rely
// on row text staying on one line.
void truncate_to_width(Canvas &canvas, const char *text, int max_width,
                       uint8_t scale, char *out, size_t out_size)
{
    if (text == nullptr) {
        out[0] = '\0';
        return;
    }
    if (canvas.text_width(text, scale) <= max_width) {
        std::snprintf(out, out_size, "%s", text);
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
    while (n > 0 &&
           canvas.text_width(buf, scale) + ellipsis_width > max_width) {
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
    std::snprintf(out, out_size, "%s", buf);
}

// Removes the final codepoint from a NUL-terminated buffer in place, skipping
// UTF-8 continuation bytes first so multi-byte characters are never cut
// mid-sequence. *len receives the new length; when nothing could be removed
// (already empty) *len is unchanged.
void drop_last_codepoint(char *buf, size_t *len)
{
    size_t n = *len;
    while (n > 0 && (static_cast<unsigned char>(buf[n - 1]) & 0xC0) == 0x80) {
        --n;
    }
    if (n == 0) {
        return;
    }
    --n;
    buf[n] = '\0';
    *len = n;
}

// Copies `text` into `out`, dropping trailing codepoints (UTF-8-safe) until it
// word-wraps to at most max_lines lines — the safety net for pathological
// names (the AI action vocabulary can carry arbitrary LLM-produced strings,
// and the overlay frame grows upward to fit the name only so far). When
// codepoints were dropped, "..." is appended as long as the marker itself
// still fits under the line cap.
void fit_name_to_lines(Canvas &canvas, const char *text, int max_width,
                       uint8_t scale, int max_lines, char *out,
                       size_t out_size)
{
    if (text == nullptr) {
        out[0] = '\0';
        return;
    }
    size_t n = std::strlen(text);
    if (n >= out_size) {
        n = out_size - 1;
    }
    std::memcpy(out, text, n);
    out[n] = '\0';
    bool dropped = false;
    while (canvas.count_wrapped_lines(out, max_width, scale) > max_lines) {
        const size_t before = n;
        drop_last_codepoint(out, &n);
        if (n == before) {
            break;  // nothing left to drop
        }
        dropped = true;
    }
    if (dropped && n + 3 < out_size) {
        std::memcpy(out + n, "...", 4);  // copies the NUL too
        while (canvas.count_wrapped_lines(out, max_width, scale) > max_lines) {
            const size_t before = n;
            drop_last_codepoint(out, &n);  // eats the dots, then real text
            if (n == before) {
                break;
            }
        }
    }
}

// Renders the container overview: title, the location's name as a subtitle,
// and one row per sub-container of the kitchen location.
void render_overview(Canvas &canvas, const AppState &state)
{
    const HomeboxData &hb = state.homebox;
    canvas.draw_text(kMargin, 24, "INVENTAR", 3, GrayLevel::Black);
    canvas.draw_line(kMargin, 90, kPageWidth - kMargin, 90, GrayLevel::Black);

    if (!hb.valid) {
        canvas.draw_text(kMargin, kOverviewFirstRowY, "KEINE DATEN", 2,
                        GrayLevel::Black);
        return;
    }
    if (hb.location_name[0] != '\0') {
        canvas.draw_text(kMargin, 106, hb.location_name, 2, GrayLevel::Black);
    }
    if (hb.container_count == 0) {
        canvas.draw_text(kMargin, kOverviewFirstRowY, "KEINE BOXEN", 2,
                        GrayLevel::Black);
        return;
    }
    char name[160];
    for (int i = 0; i < hb.container_count; ++i) {
        const int center_y = kOverviewFirstRowY + i * kOverviewRowHeight +
                             kOverviewRowHeight / 2;
        truncate_to_width(canvas, hb.containers[i].name, kContentWidth, 2,
                          name, sizeof(name));
        canvas.draw_text_vcenter(kMargin, center_y, name, 2, GrayLevel::Black);
    }
}

// Renders the item list of the opened container: title and one row per
// item. Tapping a row opens the action overlay; going back is a horizontal
// left-to-right swipe (handled in the touch layer), so there is no back
// band and the rows use the freed space.
void render_items(Canvas &canvas, const AppState &state)
{
    const HomeboxData &hb = state.homebox;
    const HomeboxContainer &container =
        hb.containers[hb.selected_container];
    char title[160];
    truncate_to_width(canvas, container.name, kContentWidth, 3, title,
                      sizeof(title));
    canvas.draw_text(kMargin, 24, title, 3, GrayLevel::Black);
    canvas.draw_line(kMargin, 90, kPageWidth - kMargin, 90, GrayLevel::Black);

    if (hb.item_count == 0) {
        canvas.draw_text(kMargin, kItemFirstRowY, "KEINE ARTIKEL", 2,
                        GrayLevel::Black);
        return;
    }
    char name[160];
    const bool searching = hb.search_id_count > 0;
    for (int i = hb.item_scroll; i < hb.item_count &&
                                  i - hb.item_scroll < kVisibleItemRows;
         ++i) {
        const HomeboxItem &item = hb.items[i];
        const int y = kItemFirstRowY +
                      (i - hb.item_scroll) * kItemRowHeight;
        const int center_y = y + kItemRowHeight / 2;

        // Search highlight: an active AI search inverts the matched rows
        // (full-bleed black band, white text) so the wanted article pops
        // out of the container's list.
        const bool highlighted =
            searching && is_search_match(hb, item.id);
        if (highlighted) {
            canvas.fill_rect(0, y, kPageWidth, kItemRowHeight,
                            GrayLevel::Black);
        }
        const GrayLevel text_color =
            highlighted ? GrayLevel::White : GrayLevel::Black;

        // Name column, cut at the codepoint boundary; the x-height band is
        // centred on the row like the shopping list's row text. Without the
        // inline action buttons the name spans nearly the full width.
        truncate_to_width(canvas, item.name, kNameRightEdge - kMargin, 2,
                          name, sizeof(name));
        canvas.draw_text_vcenter(kMargin, center_y, name, 2, text_color);

        // Quantity, right-aligned ending at the right margin.
        char qty[16];
        std::snprintf(qty, sizeof(qty), "%d", item.quantity);
        const int qty_x = kQtyRightEdge - canvas.text_width(qty, 2);
        canvas.draw_text_vcenter(qty_x, center_y, qty, 2, text_color);
    }
}

// Draws a centred action-band label: horizontally centred on the page,
// vertically centred on the band. The hit test uses the bands' Y extents.
void draw_band_label(Canvas &canvas, const char *label, int top, int bottom,
                     GrayLevel color)
{
    const int x = (kPageWidth - canvas.text_width(label, 2)) / 2;
    canvas.draw_text_vcenter(x, (top + bottom) / 2, label, 2, color);
}

// Renders the action overlay on top of the item list: the tapped item's
// full name word-wrapped on top, then the three stacked full-width action
// bands. Tapping a band executes its action immediately; Abbrechen just
// closes the overlay. The frame's top edge grows upward with the wrapped
// name; the bands' Y extents are fixed, so homebox_hit_test never moves.
void render_overlay(Canvas &canvas, const AppState &state)
{
    const HomeboxData &hb = state.homebox;
    const HomeboxItem &item = hb.items[hb.overlay_item_index];

    // The full name, wrapped to the frame's inner width. The frame's name
    // area is sized from the wrapped line count, so every character of a
    // realistic name is on screen.
    const int name_width = kOverlayW - 2 * kOverlayNamePadX;
    char name[160];
    fit_name_to_lines(canvas, item.name, name_width, 2,
                      kOverlayNameMaxLines, name, sizeof(name));
    const FontMetrics &metrics = font_metrics();
    const int line_pitch = (metrics.ascent + metrics.descent) * 2;
    const int lines = canvas.count_wrapped_lines(name, name_width, 2);
    int frame_top = kOverlayBand1Top - 2 * kOverlayNamePadY - lines * line_pitch;
    if (frame_top < kOverlayMinTop) {
        frame_top = kOverlayMinTop;
    }
    const int frame_height = kOverlayBand3Bottom - frame_top;

    // Erase the item rows showing through the box, then frame it.
    canvas.fill_rect(kOverlayX + 1, frame_top + 1, kOverlayW - 2,
                     frame_height - 2, GrayLevel::White);
    canvas.draw_rect(kOverlayX, frame_top, kOverlayW, frame_height,
                     GrayLevel::Black);
    // Hairlines between the action bands make the full-width tap targets
    // visible as a table of choices.
    canvas.draw_line(kOverlayX, kOverlayBand2Top,
                     kOverlayX + kOverlayW - 1, kOverlayBand2Top,
                     GrayLevel::Black);
    canvas.draw_line(kOverlayX, kOverlayBand3Top,
                     kOverlayX + kOverlayW - 1, kOverlayBand3Top,
                     GrayLevel::Black);

    // The name block sits top-aligned in the frame's name area, which the
    // frame_top computation sized to fit exactly.
    canvas.draw_text_wrapped(kOverlayX + kOverlayNamePadX,
                             frame_top + kOverlayNamePadY, name_width, name,
                             2, GrayLevel::Black);

    // The primary band decreases the quantity while more than one is left,
    // and deletes the item otherwise; the companion band does the same and
    // additionally puts the item on the Koffan shopping list.
    const bool many = item.quantity > 1;
    draw_band_label(canvas, many ? "-1" : "Löschen", kOverlayBand1Top,
                    kOverlayBand1Bottom, GrayLevel::Black);
    draw_band_label(canvas, many ? "-1+Zettel" : "Löschen+Zettel",
                    kOverlayBand2Top, kOverlayBand2Bottom, GrayLevel::Black);
    draw_band_label(canvas, "Abbrechen", kOverlayBand3Top,
                    kOverlayBand3Bottom, GrayLevel::Black);
}

// Renders the stock-confirm bottom sheet on top of the item list: the
// article's name (one line, ellipsized when long), the fixed question
// below it, then the Ja / Nein bands. The highlighted, matched rows stay
// visible above it; while the sheet is open every tap routes through the
// two bands (see homebox_hit_test), so the list can neither scroll nor
// open an overlay.
void render_stock_confirm(Canvas &canvas, const AppState &state)
{
    const HomeboxData &hb = state.homebox;
    // Full-width sheet: erase the rows showing through it, then frame it.
    canvas.fill_rect(1, kStockSheetTop + 1, kPageWidth - 2,
                     kStockNeinBottom - kStockSheetTop - 2, GrayLevel::White);
    canvas.draw_rect(0, kStockSheetTop, kPageWidth,
                     kStockNeinBottom - kStockSheetTop, GrayLevel::Black);
    // Hairlines separate the two button bands, like the action overlay.
    canvas.draw_line(0, kStockJaTop, kPageWidth - 1, kStockJaTop,
                     GrayLevel::Black);
    canvas.draw_line(0, kStockNeinTop, kPageWidth - 1, kStockNeinTop,
                     GrayLevel::Black);

    // Line 1: the article's name in quotes, cut codepoint-safely to one
    // full-width line (ellipsis when cut) so no name can overflow into
    // the buttons. Lines 2+: the fixed ask, word-wrapped below it.
    const int text_width = kPageWidth - 2 * kStockSheetPad;
    char quoted[180];
    std::snprintf(quoted, sizeof(quoted), "„%s“", hb.stock_confirm_name);
    char name_line[180];
    truncate_to_width(canvas, quoted, text_width, 2, name_line,
                      sizeof(name_line));
    canvas.draw_text(kStockSheetPad, kStockQuestionTop, name_line, 2,
                     GrayLevel::Black);
    const FontMetrics &metrics = font_metrics();
    const int pitch = (metrics.ascent + metrics.descent) * 2;
    canvas.draw_text_wrapped(kStockSheetPad, kStockQuestionTop + pitch,
                             text_width,
                             "liegt schon im Inventar — trotzdem zum Zettel?",
                             2, GrayLevel::Black);

    draw_band_label(canvas, "JA, DOCH HINZUFÜGEN", kStockJaTop,
                    kStockJaBottom, GrayLevel::Black);
    draw_band_label(canvas, "NEIN, DANN NICHT", kStockNeinTop,
                    kStockNeinBottom, GrayLevel::Black);
}

}  // namespace

void homebox_page_render(Canvas &canvas, const AppState &state)
{
    canvas.clear(GrayLevel::White);
    const HomeboxData &hb = state.homebox;
    const bool overview = homebox_overview_shown(state);
    if (overview) {
        render_overview(canvas, state);
    } else {
        render_items(canvas, state);
    }
    if (hb.stock_confirm_open) {
        render_stock_confirm(canvas, state);
    } else if (hb.overlay_open) {
        render_overlay(canvas, state);
    }
}

int homebox_visible_rows()
{
    return kVisibleItemRows;
}

bool homebox_overview_shown(const AppState &state)
{
    const HomeboxData &hb = state.homebox;
    return hb.selected_container < 0 ||
           hb.selected_container >= hb.container_count;
}

HomeboxHit homebox_hit_test(const AppState &state, int page_x, int page_y,
                             int &index)
{
    index = -1;
    (void)page_x;  // every hit region is a full-width Y band
    const HomeboxData &hb = state.homebox;

    // While the stock-confirm sheet is open every tap routes through its
    // two bands: the question line is not a target, everything outside the
    // sheet is ignored (the list behind cannot scroll or open overlays).
    if (hb.stock_confirm_open) {
        if (page_y >= kStockJaTop && page_y < kStockJaBottom) {
            return HomeboxHit::StockConfirmAdd;
        }
        if (page_y >= kStockNeinTop && page_y < kStockNeinBottom) {
            return HomeboxHit::StockConfirmSkip;
        }
        return HomeboxHit::None;
    }

    // While the action overlay is open every tap routes through it: the
    // three button bands are full-width Y bands, X is ignored on purpose.
    if (hb.overlay_open) {
        if (page_y >= kOverlayBand1Top && page_y < kOverlayBand1Bottom) {
            return HomeboxHit::OverlayPrimary;
        }
        if (page_y >= kOverlayBand2Top && page_y < kOverlayBand2Bottom) {
            return HomeboxHit::OverlayCompanion;
        }
        if (page_y >= kOverlayBand3Top && page_y < kOverlayBand3Bottom) {
            return HomeboxHit::OverlayCancel;
        }
        return HomeboxHit::None;
    }

    const bool overview = homebox_overview_shown(state);
    if (overview) {
        // Arithmetic Y bands, the shopping-list convention: visible container
        // k is drawn at [first + height*k, first + height*(k+1)).
        if (page_y >= kOverviewFirstRowY) {
            const int row = (page_y - kOverviewFirstRowY) / kOverviewRowHeight;
            if (row < hb.container_count) {
                index = row;
                return HomeboxHit::Container;
            }
        }
        return HomeboxHit::None;
    }

    // Item view: any tap inside a drawn row opens the action overlay. Going
    // back is a horizontal left-to-right swipe (touch layer), not a tap, so
    // there is no back band to hit-test any more.
    if (page_y >= kItemFirstRowY) {
        const int row = (page_y - kItemFirstRowY) / kItemRowHeight;
        if (row >= kVisibleItemRows) {
            return HomeboxHit::None;  // below the last drawn row
        }
        const int item_index = hb.item_scroll + row;
        if (item_index >= hb.item_count) {
            return HomeboxHit::None;
        }
        index = item_index;
        return HomeboxHit::Item;
    }
    return HomeboxHit::None;
}
