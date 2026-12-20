#include "page.h"

#include "shopping_list_page.h"
#include "meal_plan_page.h"
#include "recipe_page.h"
#include "homebox_page.h"
#include "ai_voice_page.h"

namespace {

// Dot geometry shared by every list-style page: 8 px blocks with 8 px gaps,
// centred horizontally. Top row sits under the title rule (y=90), bottom
// row under the last content row (y=755) — the same positions the shopping
// list has always used.
constexpr int kDotSize = 8;
constexpr int kDotGap = 8;
constexpr int kDotTopY = 101;
constexpr int kDotBottomY = 755;

}  // namespace

void draw_scroll_dots(Canvas &canvas, bool top, bool bottom)
{
    const int dots_width = 3 * kDotSize + 2 * kDotGap;
    const int dots_x = (static_cast<int>(canvas.width()) - dots_width) / 2;
    const int dot_ys[2] = {kDotTopY, kDotBottomY};
    const bool show[2] = {top, bottom};
    for (int side = 0; side < 2; ++side) {
        if (!show[side]) {
            continue;
        }
        for (int d = 0; d < 3; ++d) {
            canvas.fill_rect(dots_x + d * (kDotSize + kDotGap), dot_ys[side],
                            kDotSize, kDotSize, GrayLevel::Black);
        }
    }
}

void render_current_page(Canvas &canvas, const AppState &state)
{
    switch (state.current_page) {
    case PageId::ShoppingList:
        shopping_list_page_render(canvas, state);
        break;
    case PageId::MealPlan:
        meal_plan_page_render(canvas, state);
        break;
    case PageId::Recipe:
        recipe_page_render(canvas, state);
        break;
    case PageId::Homebox:
        homebox_page_render(canvas, state);
        break;
    case PageId::AiVoice:
        ai_voice_page_render(canvas, state);
        break;
    }
}
