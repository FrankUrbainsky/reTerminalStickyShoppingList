#include "homebox_page.h"

#include <cstdio>
#include <cstring>

#include "font.h"
#include "page.h"

namespace {

constexpr int kPageWidth = 480;
constexpr int kMargin = 40;
constexpr int kContentWidth = kPageWidth - 2 * kMargin;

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
// Tapping an item row opens this overlay: the item's name on top, then the
// three stacked full-width action bands (primary action, companion action,
// Abbrechen). Tapping a band executes its action immediately. Bands are
// full-width Y bands: the hit test ignores X entirely.
constexpr int kOverlayX = 40;
constexpr int kOverlayY = 260;
constexpr int kOverlayW = 400;
constexpr int kOverlayH = 280;
constexpr int kOverlayNameCenterY = 300;
constexpr int kOverlayBand1Top = 348;
constexpr int kOverlayBand1Bottom = 412;
constexpr int kOverlayBand2Top = 412;
constexpr int kOverlayBand2Bottom = 476;
constexpr int kOverlayBand3Top = 476;
constexpr int kOverlayBand3Bottom = 540;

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
    for (int i = hb.item_scroll; i < hb.item_count &&
                                  i - hb.item_scroll < kVisibleItemRows;
         ++i) {
        const HomeboxItem &item = hb.items[i];
        const int y = kItemFirstRowY +
                      (i - hb.item_scroll) * kItemRowHeight;
        const int center_y = y + kItemRowHeight / 2;

        // Name column, cut at the codepoint boundary; the x-height band is
        // centred on the row like the shopping list's row text. Without the
        // inline action buttons the name spans nearly the full width.
        truncate_to_width(canvas, item.name, kNameRightEdge - kMargin, 2,
                          name, sizeof(name));
        canvas.draw_text_vcenter(kMargin, center_y, name, 2, GrayLevel::Black);

        // Quantity, right-aligned ending at the right margin.
        char qty[16];
        std::snprintf(qty, sizeof(qty), "%d", item.quantity);
        const int qty_x = kQtyRightEdge - canvas.text_width(qty, 2);
        canvas.draw_text_vcenter(qty_x, center_y, qty, 2, GrayLevel::Black);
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
// name, then the three stacked full-width action bands. Tapping a band
// executes its action immediately; Abbrechen just closes the overlay.
void render_overlay(Canvas &canvas, const AppState &state)
{
    const HomeboxData &hb = state.homebox;
    // Erase the item rows showing through the box, then frame it.
    canvas.fill_rect(kOverlayX + 1, kOverlayY + 1, kOverlayW - 2, kOverlayH - 2,
                     GrayLevel::White);
    canvas.draw_rect(kOverlayX, kOverlayY, kOverlayW, kOverlayH,
                     GrayLevel::Black);
    // Hairlines between the action bands make the full-width tap targets
    // visible as a table of choices.
    canvas.draw_line(kOverlayX, kOverlayBand2Top,
                     kOverlayX + kOverlayW - 1, kOverlayBand2Top,
                     GrayLevel::Black);
    canvas.draw_line(kOverlayX, kOverlayBand3Top,
                     kOverlayX + kOverlayW - 1, kOverlayBand3Top,
                     GrayLevel::Black);

    const HomeboxItem &item = hb.items[hb.overlay_item_index];
    char name[160];
    truncate_to_width(canvas, item.name, kOverlayW - 40, 2, name,
                      sizeof(name));
    const int name_x =
        kOverlayX + (kOverlayW - canvas.text_width(name, 2)) / 2;
    canvas.draw_text_vcenter(name_x, kOverlayNameCenterY, name, 2,
                             GrayLevel::Black);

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
    if (hb.overlay_open) {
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
