#pragma once

#include <cstdint>

#include "esp_err.h"

class Canvas;

// Book-style orientation: pages render in a portrait coordinate system
// (480 wide x 800 tall) and the device is mounted rotated 90 degrees,
// like a flip calendar. The physical panel is still 800 x 480; the display
// layer transposes between the two.
constexpr uint16_t kStickyDisplayWidth = 480;
constexpr uint16_t kStickyDisplayHeight = 800;
constexpr uint16_t kPanelWidth = 800;
constexpr uint16_t kPanelHeight = 480;

// Mounting direction for the book-style transpose. true: the device's top
// edge points right after rotation; false: it points left. Flip this single
// constant if the rendered content appears upside down.
constexpr bool kBookRotateClockwise = false;

// Initializes SPI2, powers and detects SSD1677/SSD2677, and creates the framebuffer.
esp_err_t sticky_display_init();

// Returns the drawing surface after sticky_display_init() succeeds.
Canvas *sticky_display_canvas();

// Mode of the most recent successful refresh, for application diagnostics.
const char *sticky_display_last_refresh_mode();

// Transposes the portrait canvas into the panel's landscape layout and sends
// it to the panel. Canvas coordinates are a normal 480 x 800, top-left-origin
// portrait system; the 90-degree transpose is handled internally. Uses the
// adaptive cycle: 7 fast B/W DU partials, then one monochrome full drive
// every 8th refresh to clear accumulated ghosting (see sticky_display.cpp).
// The display stays pure B/W by design.
esp_err_t sticky_display_refresh();

// Four-level (Gray4) full drive: the only way to show anti-aliased glyph
// edges on this panel (the SSD1677's 4-level OTP waveform has no partial
// form, so AA can only exist on a full drive); costs a full-panel drive
// (~2-3 s). Not part of the default cycle — the field AA proved too subtle,
// so the cycle keeps pure B/W.
esp_err_t sticky_display_refresh_gray4();

// Refreshes black-and-white changes made to Canvas since the previous refresh.
// Sends a full comparison frame through the detected controller's driver;
// that transfer and the portrait-to-panel transpose are handled internally.
// After 20 successful partial refreshes, or after a refresh failure, the
// next partial request is promoted to a monochrome full refresh.
esp_err_t sticky_display_refresh_partial();

// Refreshes the full screen with the panel's black-and-white waveform.
// Intended for pages that contain only Black and White canvas pixels.
esp_err_t sticky_display_refresh_monochrome();

// Clears the physical panel to white and clears the framebuffer.
esp_err_t sticky_display_clear();

// Called by the app after its event queue has been idle. The next refresh
// resumes/reinitializes through the official component's prepare path.
// SSD1677 Gray4 already powers down its analog/clock and skips extra standby.
esp_err_t sticky_display_standby();

// Puts the panel controller to sleep while retaining its supply, matching
// the official display lifecycle. This is separate from turning off EPD_EN.
esp_err_t sticky_display_sleep();
