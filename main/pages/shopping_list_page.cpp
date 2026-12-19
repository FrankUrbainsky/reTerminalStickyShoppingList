#include "shopping_list_page.h"

#include <cstdio>

#include "page.h"

namespace {

// Row geometry shared by the renderer and the touch hit test.
constexpr int kFirstRowY = 120;
constexpr int kRowHeight = 40;
// Rows that fit between the title rule (y=90) and the bottom of the page.
constexpr int kVisibleRows = 16;

}  // namespace

int shopping_list_visible_rows()
{
    return kVisibleRows;
}

void shopping_list_page_render(Canvas &canvas, const AppState &state)
{
    canvas.clear(GrayLevel::White);

    // Title bar (book style: 480 x 800 portrait)
    canvas.draw_text(40, 24, "EINKAUFSZETTEL", 3, GrayLevel::Black);
    canvas.draw_line(40, 90, 440, 90, GrayLevel::Black);

    if (!state.shopping_list.valid || state.shopping_list.count == 0) {
        canvas.draw_text(40, 120, "KEINE ARTIKEL", 2, GrayLevel::Black);
    } else {
        const int scroll = state.shopping_list_scroll;
        int y = kFirstRowY;
        for (int i = scroll; i < state.shopping_list.count &&
                      i - scroll < kVisibleRows; ++i) {
            const ShoppingItem &item = state.shopping_list.items[i];
            // Draw a checkbox and the item name. The text is optically
            // centred on the checkbox (its x-height band matches the box).
            const int box_x = 40;
            canvas.draw_rect(box_x, y, 20, 20, GrayLevel::Black);
            if (item.completed) {
                canvas.fill_rect(box_x + 4, y + 4, 12, 12, GrayLevel::Black);
            }
            canvas.draw_text_vcenter(70, y + 10, item.name, 2,
                                     GrayLevel::Black);
            y += kRowHeight;
        }

        // Scroll-direction markers: three centred solid dots when the list
        // continues beyond the visible window (top: scroll up available,
        // bottom: scroll down available). Drawn as blocks, not text: the
        // font's period glyph is a 1x2 px speck and its dy=12 offset makes
        // draw_text's y argument misleading for markers.
        constexpr int kDotSize = 8;
        constexpr int kDotGap = 8;
        const int dots_width = 3 * kDotSize + 2 * kDotGap;
        const int dots_x =
            (static_cast<int>(canvas.width()) - dots_width) / 2;
        const int dot_ys[2] = {101, 755};  // top: under the title rule;
                                            // bottom: under the last row.
        if (scroll > 0) {
            for (int d = 0; d < 3; ++d) {
                canvas.fill_rect(dots_x + d * (kDotSize + kDotGap), dot_ys[0],
                                kDotSize, kDotSize, GrayLevel::Black);
            }
        }
        if (scroll + kVisibleRows < state.shopping_list.count) {
            for (int d = 0; d < 3; ++d) {
                canvas.fill_rect(dots_x + d * (kDotSize + kDotGap), dot_ys[1],
                                kDotSize, kDotSize, GrayLevel::Black);
            }
        }
    }
}

int shopping_list_item_index_at(const AppState &state, int page_y)
{
    if (!state.shopping_list.valid || state.shopping_list.count == 0) {
        return -1;
    }
    // Hit zones line up exactly with the drawn row bands: visible row k is
    // drawn at [kFirstRowY + kRowHeight*k, kFirstRowY + kRowHeight*(k+1)).
    // The old grid started 20 px higher, so the bottom half (and exact
    // middle) of every drawn row resolved to the row below it.
    if (page_y < kFirstRowY) {
        return -1;
    }
    const int visible_offset = (page_y - kFirstRowY) / kRowHeight;
    if (visible_offset >= kVisibleRows) {
        return -1;  // below the last visible row
    }
    const int index = state.shopping_list_scroll + visible_offset;
    if (index >= state.shopping_list.count) {
        return -1;
    }
    return index;
}