#!/usr/bin/env python3
"""Generate main/ui/thinker_icon_data.h from scripts/assets/thinker.png.

The Thinker clip art (CoolClips.com) stands in for the "waiting for the
answer" screen of the AI voice view. The panel is 1 bpp, so the raster is
reduced to pure black/white at the full 480 px screen width:

  1. the content mask comes from the image's alpha channel when it carries a
     meaningful one (the dithered b/w thinker.png uses transparency for the
     background and keeps its dither pattern in the luminance channel);
     otherwise the uniform background is flood-filled from the image border,
  2. the mask is upscaled to the full screen width — nearest-neighbour for an
     already dithered source (preserves the dither dots), Lanczos + re-threshold
     for a smooth silhouette (cleans up pixel edges),
  3. the result is packed MSB-first, row-major, one bit per pixel,
     set = ink (black), like main/ui/mic_icon_data.h.

Run this whenever thinker.png changes:

    python3 scripts/gen_thinker_icon.py

Requires Pillow (pip install pillow — same dep gen_font.py already uses).
"""
import collections
import pathlib
import sys

try:
    from PIL import Image
except ImportError as exc:
    sys.exit(f"missing dependency ({exc.name}): pip install pillow")

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC_PATH = ROOT / "scripts" / "assets" / "thinker.png"
OUT_PATH = ROOT / "main" / "ui" / "thinker_icon_data.h"

# Full screen width; the height follows from the source aspect ratio.
TARGET_WIDTH = 480

# Luminance distance to the border colour that still counts as background
# (flood-fill fallback path only).
BACKGROUND_TOLERANCE = 30


def flood_fill_background(img):
    """Return a pure b/w L image (fallback for sources without alpha):
    background pixels white, figure pixels black."""
    gray = img.convert("L")
    width, height = gray.size
    pixels = gray.load()

    # The background colour: the most common value along the border.
    border = collections.Counter()
    for x in range(width):
        border[pixels[x, 0]] += 1
        border[pixels[x, height - 1]] += 1
    for y in range(height):
        border[pixels[0, y]] += 1
        border[pixels[width - 1, y]] += 1
    background = border.most_common(1)[0][0]

    background_mask = Image.new("1", (width, height), 0)
    mask_pixels = background_mask.load()
    seen = bytearray(width * height)
    queue = collections.deque()

    # Seed the fill with border pixels only; the figure touches the bottom
    # edge (its plinth), so a border pixel that does not match the
    # background colour must not be swallowed.
    def seed(x, y):
        if not seen[y * width + x] and abs(pixels[x, y] - background) <= BACKGROUND_TOLERANCE:
            seen[y * width + x] = 1
            queue.append((x, y))

    for x in range(width):
        seed(x, 0)
        seed(x, height - 1)
    for y in range(height):
        seed(0, y)
        seed(width - 1, y)

    while queue:
        x, y = queue.popleft()
        mask_pixels[x, y] = 1  # background
        for nx, ny in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
            if 0 <= nx < width and 0 <= ny < height and not seen[ny * width + nx]:
                if abs(pixels[nx, ny] - background) <= BACKGROUND_TOLERANCE:
                    seen[ny * width + nx] = 1
                    queue.append((nx, ny))

    # Background -> white, figure -> black ink.
    silhouette = Image.new("L", (width, height), 0)
    sil_pixels = silhouette.load()
    for y in range(height):
        for x in range(width):
            sil_pixels[x, y] = 255 if mask_pixels[x, y] else 0
    return silhouette


def extract_ink(img):
    """Return (pure b/w L image, dithered flag); 0 = ink, 255 = paper.

    When the source carries a meaningful transparency channel (both fully
    transparent and fully opaque pixels), the opaque dark pixels are the ink
    and the dither pattern is kept as-is. Otherwise fall back to the
    border flood-fill.
    """
    if img.mode in ("LA", "La", "RGBA", "PA"):
        rgba = img.convert("RGBA")
        alpha = rgba.getchannel("A")
        bins = alpha.histogram()
        if bins[0] > 0 and bins[255] > 0:
            gray = img.convert("L")
            out = Image.new("L", img.size, 255)
            ap = alpha.load()
            gp = gray.load()
            op = out.load()
            width, height = img.size
            for y in range(height):
                for x in range(width):
                    if ap[x, y] >= 128 and gp[x, y] < 128:
                        op[x, y] = 0  # opaque and dark -> ink
            return out, True
    return flood_fill_background(img), False


def main() -> None:
    src = Image.open(SRC_PATH)
    ink, dithered = extract_ink(src)
    width, height = ink.size

    target_height = round(height * TARGET_WIDTH / width)
    # A dithered source is already pure black/white: nearest-neighbour keeps
    # the dither dots intact. A flood-filled silhouette gets Lanczos smoothing
    # plus a re-threshold to clean up the pixel edges.
    resample = Image.NEAREST if dithered else Image.LANCZOS
    resized = ink.resize((TARGET_WIDTH, target_height), resample)
    px = resized.load()
    bits = bytearray(TARGET_WIDTH * target_height // 8)
    for y in range(target_height):
        for x in range(TARGET_WIDTH):
            if px[x, y] < 128:  # black pixel = ink
                bit_index = y * TARGET_WIDTH + x
                bits[bit_index >> 3] |= 0x80 >> (bit_index & 7)

    lines = []
    for i in range(0, len(bits), 32):
        chunk = bits[i : i + 32]
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",")

    OUT_PATH.write_text(
        "\n".join(
            [
                "// Generated by scripts/gen_thinker_icon.py — do not edit.",
                "#pragma once",
                "",
                "#include <cstdint>",
                "",
                f"constexpr int kThinkerIconWidth = {TARGET_WIDTH};",
                f"constexpr int kThinkerIconHeight = {target_height};",
                "",
                "// 1 bpp, MSB-first, row-major; set bit = ink (black).",
                "constexpr uint8_t kThinkerIconBitmap[] = {",
                *lines,
                "};",
                "",
            ]
        )
    )
    ink_count = sum(bin(b).count("1") for b in bits)
    mode = "dithered (nearest)" if dithered else "silhouette (lanczos)"
    print(f"wrote {OUT_PATH} ({len(bits)} bytes, {ink_count} ink pixels, {mode})")


if __name__ == "__main__":
    main()