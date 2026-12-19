# Backlog

## Bugs

- **Koffan `\uXXXX` escapes are not decoded** — item names containing `&`
  (e.g. "Erdnuss M&M's") render as `u0026` in the shopping list. Koffan
  sends `&` as the JSON escape `\u0026`; `extract_string_field` in
  `main/app/app_data.cpp` drops the backslash but leaves `u0026`. Fix:
  decode `\uXXXX` (BMP is enough) in `extract_string_field`. Affects every
  string the walker extracts, so fix it there once.

## Features (parked)

- Mealie recipe drill-down (tap a meal → ingredients)
- Deep sleep / power management
- AI voice view via Open WebUI (`:3000`)
- Final visual pass over all pages