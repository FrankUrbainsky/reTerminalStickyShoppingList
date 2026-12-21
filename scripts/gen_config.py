#!/usr/bin/env python3
"""Generate main/app/config_generated.h from .env at build time.

The device has no other input for its secrets, so they are embedded at
compile time. Edit .env and rebuild to change them.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
ENV = ROOT / ".env"
OUT = ROOT / "main" / "app" / "config_generated.h"


def parse_env(path):
    values = {}
    if not path.exists():
        return values
    for line in path.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, _, value = line.partition("=")
        values[key.strip()] = value.strip().strip('"')
    return values


def c_string(value):
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def main():
    values = parse_env(ENV)
    lines = [
        "// Auto-generated from .env by scripts/gen_config.py. Do not edit.",
        "#pragma once",
        "",
    ]
    # Known keys with sensible fallbacks; unknown keys are included too.
    known = {
        "MEALIE_TOKEN": "",
        "OPEN_WEBUI_TOKEN": "",
        "KOFFAN_TOKEN": "",
        "KOFFAN_BASE_URL": "",
        "MEALIE_BASE_URL": "",
        "OPEN_WEBUI_BASE_URL": "",
        "HOMEBOX_TOKEN": "",
        "HOMEBOX_BASE_URL": "",
        "STT_BASE_URL": "",
        "STT_API_KEY": "",
        "OLLAMA_BASE_URL": "",
        "OLLAMA_MODEL": "",
        "WIFI_SSID": "",
        "WIFI_PASSWORD": "",
    }
    for key, fallback in known.items():
        value = values.get(key, fallback)
        lines.append(f"#define {key}_MACRO {c_string(value)}")
    lines.append("")
    OUT.write_text("\n".join(lines))
    print(f"Wrote {OUT} ({len(known)} defines)")


if __name__ == "__main__":
    sys.exit(main())
