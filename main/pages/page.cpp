#include "page.h"

#include "shopping_list_page.h"
#include "meal_plan_page.h"
#include "recipe_page.h"
#include "homebox_page.h"
#include "ai_voice_page.h"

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
