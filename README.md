# reTerminal Sticky — Kitchen Terminal

Custom firmware for the Seeed reTerminal Sticky (ESP32-S3 e-ink card) that turns it
into a German-language kitchen wall terminal:

| Page | Source | What you can do |
|---|---|---|
| Shopping list | Koffan | Toggle items done/undone |
| Meal plan | Mealie | Day view of the household meal plan; tap a meal to drill into its recipe |
| Inventory | Homebox | Browse the kitchen containers and their items |
| AI voice | whisper STT + Ollama | Push-to-talk voice assistant with on-device tool calls |

Plus deep sleep between uses and a once-per-day battery self-check that warns on the
sleeping panel when the charge is low.

## Hardware

- Seeed reTerminal Sticky: ESP32-S3, 32 MB flash, octal PSRAM
- 480×800 e-ink panel (portrait), GT911 capacitive touch, PDM microphone, buzzer
- BQ27220 battery gauge on the sensor I2C1 bus (address 0x55)
- Buttons: UP/DOWN cycle pages; OK/power confirms and doubles as the AI push-to-talk;
  GPIO4 wakes the device from deep sleep
- USB serial (CH340) for flashing and logs — it stays enumerated even during deep sleep

## Configuration

Everything home-specific lives in `.env` (gitignored). `scripts/gen_config.py` embeds
the values as `*_MACRO` string literals in `main/app/config_generated.h` (also
gitignored) — run it after every `.env` change, then rebuild:

```bash
cp .env.example .env    # then fill in
python3 scripts/gen_config.py
```

| Key | Meaning |
|---|---|
| `WIFI_SSID`, `WIFI_PASSWORD` | Home WiFi (the ESP32-S3 is 2.4 GHz only) |
| `KOFFAN_BASE_URL`, `KOFFAN_TOKEN` | Koffan instance and its API token |
| `KOFFAN_SECTION_ID` | Section holding the shopping list (fresh Koffan installs use `1`; check `GET /api/v1/sections`) |
| `MEALIE_BASE_URL`, `MEALIE_TOKEN` | Mealie instance and a long-lived account token. The household is resolved server-side from the token — the `/api/households/...` paths used here carry no household segment |
| `HOMEBOX_BASE_URL`, `HOMEBOX_TOKEN` | Homebox instance and its API token |
| `HOMEBOX_LOCATION` | The Homebox *location name* whose containers are shown (e.g. `Küche`). Container UUIDs are looked up by name at runtime — never hardcoded |
| `STT_BASE_URL`, `STT_API_KEY`, `STT_LANGUAGE` | OpenAI-compatible `/v1/audio/transcriptions` endpoint (e.g. a whisper.cpp server) and the whisper language code |
| `OLLAMA_BASE_URL`, `OLLAMA_MODEL` | LLM backend; the model tag must exist on the server |

Notes:

- The UI strings are German by design, and the date math assumes German/EU time
  (CET/CEST). The device has no RTC of its own: "today" is anchored on the Mealie
  server's `Date` response header, so an empty meal-plan day still shows a date and
  the day arrows navigate.
- Tokens are deliberately never copied into notes or committed anywhere.

## Build and flash

Requirements: ESP-IDF v6.x (developed with v6.1.1), target `esp32s3` (preset in
`sdkconfig.defaults`: 32 MB flash, octal PSRAM, task WDT panic). The asset generators
in `scripts/` need Python with Pillow.

```bash
. "$IDF_PATH/export.sh"
idf.py build flash monitor
```

Or use the helper, which builds, flashes to `/dev/ttyACM0` and captures the boot log:

```bash
scripts/flash-run.sh 20    # capture_seconds; logs in /tmp/opencode/
```

## Usage

- **Up/Down** cycle shopping list → meal plan → inventory. The recipe drill-down
  belongs to the meal-plan slot: Up/Down from a recipe rejoins the main cycle.
- **Meal plan**: tap `<`/`>` in the date line to change days; tap a planned meal to
  open its recipe.
- **Shopping list**: tap an item to toggle it in Koffan.
- **AI voice**: press and hold OK/power ("NEHME AUF …"), speak, release. Recordings
  under 1 s are dropped silently and restore the previous view. While the answer is
  being generated the panel shows only the thinker icon. To leave the response view,
  tap OK/power or swipe horizontally in either direction — both restore the view the
  session opened from. The assistant can add items
  to the shopping list — checking the Homebox inventory first and asking Ja/Nein
  before duplicating a stocked item — and search the inventory.
- **Deep sleep** after 10 min idle (30 min on recipe/AI pages); the power button
  wakes the device.
- **Battery**: checked once per 24 h via a timer wake; below 20 % SOC a large hollow
  battery icon is painted on the panel, which holds it across deep sleep.

## Repository layout

```
main/
  app/        state machine, data fetching, date math, AI pipeline
  board/      deep sleep, battery gauge (raw I2C)
  devices/    display, touch, buttons, mic, buzzer
  net/        HTTP client, WiFi
  pages/      per-page rendering
  ui/         canvas, font layer, generated icon data
components/   local ESP-IDF components (gt911, seeed_epaper, button, ...)
scripts/      config/asset generators, flash helper
fonts/        source fonts (OFL)
```

Generated files — regenerate, never edit:

| File | Generator | Source |
|---|---|---|
| `main/app/config_generated.h` | `scripts/gen_config.py` | `.env` |
| `main/ui/font_data.h`, `font_kern_data.h` | `scripts/gen_font.py` | `fonts/NotoSans.ttf` |
| `main/ui/mic_icon_data.h` | `scripts/gen_mic_icon.py` | `scripts/assets/microphone.svg` |
| `main/ui/thinker_icon_data.h` | `scripts/gen_thinker_icon.py` | `scripts/assets/thinker.png` |

## Development notes

- The AI worker task's stack must live in PSRAM (`xTaskCreateWithCaps` with
  `MALLOC_CAP_SPIRAM`; tear down with `vTaskDeleteWithCaps`, a plain `vTaskDelete`
  leaks it). Plain `xTaskCreate()` forces internal RAM, which fragments to ~18 KB
  free mid round trip — a 32 KB internal stack fails with `ESP_ERR_NO_MEM`.
- ESP-IDF counts `xTaskCreate` stack sizes in **bytes**.
- Backtraces: `xtensa-esp32s3-elf-addr2line -f -C -p -e build/reterminal_sticky.elf <pcs>`
- The CH340 bridge stays enumerated during deep sleep; use a reopen loop when
  cycling the device from scripts.
- `components/bq27220` and `components/pcf8563` are unused leftovers (the gauge is
  spoken to via raw I2C in `main/board/battery.cpp`; there is no RTC).