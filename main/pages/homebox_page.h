#pragma once

#include "app_state.h"
#include "canvas.h"

// Touch hit regions of the Homebox inventory view. The action overlay
// re-routes every tap while it is open (see homebox_hit_test).
enum class HomeboxHit {
    None,
    Container,       // an overview row was tapped
    Item,            // an item row was tapped (opens the action overlay)
    OverlayPrimary,  // the overlay's first action band (−1 / Löschen)
    OverlayCompanion,  // the overlay's second action band (… + Zettel)
    OverlayCancel,   // the overlay's Abbrechen band
    StockConfirmAdd,  // the stock sheet's Ja band (voice add_to_list)
    StockConfirmSkip,  // the stock sheet's Nein band
};

// Renders the Homebox inventory (container overview or an open container's
// item list, with the action overlay on top) into the canvas.
void homebox_page_render(Canvas &canvas, const AppState &state);

// Touch hit test in page space (480 x 800 portrait). All hit regions are
// full-width Y bands, so page_x is unused. When the result carries a row
// (Container, Item), index receives the tapped row's index in
// state.homebox; otherwise index is set to -1.
HomeboxHit homebox_hit_test(const AppState &state, int page_x, int page_y,
                             int &index);

// Number of item rows that fit between the title rule and the page bottom.
int homebox_visible_rows();

// True when the Homebox page shows the container overview rather than an
// open container's item list. The app layer uses this to pick the touch
// swipe mode (ignored on the overview, vertical scrolling plus a
// left-to-right back gesture in the item view).
bool homebox_overview_shown(const AppState &state);