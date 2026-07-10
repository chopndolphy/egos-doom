#!/usr/bin/env python3
"""Convert a PNG image to raw XR24 (BGRX, 32bpp) binary format."""

import sys
from pathlib import Path
from typing import Optional

try:
    from PIL import Image
except ImportError:
    sys.exit("Pillow is required. Install it with:  pip install Pillow")


# The logo is stored at 1/SCALE_DOWN of the target screen resolution to
# reduce how many disk blocks ramfb_init has to read at boot. The ramfb
# driver nearest-neighbor upscales by this same factor on startup, so
# this constant MUST match LOGO_SCALE in earth/dev_ramfb.c.
SCALE_DOWN = 2

# Source image and converted output both live in the repo's assets/ folder
# (this script lives in scripts/, so assets/ is a sibling of its parent).
ASSETS_DIR = Path(__file__).resolve().parent.parent / "assets"
DEFAULT_INPUT = ASSETS_DIR / "egos.png"
DEFAULT_OUTPUT = ASSETS_DIR / "egos_logo.bin"


def png_to_xr24(input_path: str, output_path: Optional[str] = None) -> None:
    src = Path(input_path)
    if not src.exists():
        sys.exit(f"File not found: {src}")

    dst = Path(output_path) if output_path else src.with_suffix(".bin")

    img = Image.open(src).convert("RGBA")
    if SCALE_DOWN > 1:
        img = img.resize(
            (img.width // SCALE_DOWN, img.height // SCALE_DOWN),
            Image.LANCZOS,
        )
    w, h = img.size
    pixels = img.tobytes()  # R, G, B, A sequence

    # XR24 = B, G, R, X (padding 0xFF) per pixel
    buf = bytearray(w * h * 4)
    for i in range(0, len(pixels), 4):
        j = i  # same stride, just reorder
        buf[j]     = pixels[i + 2]  # B
        buf[j + 1] = pixels[i + 1]  # G
        buf[j + 2] = pixels[i]      # R
        buf[j + 3] = 0xFF           # X (padding)

    dst.write_bytes(buf)

    print(f"Done!")
    print(f"  Image:    {w} x {h}")
    print(f"  Format:   XR24 (BGRX, 32bpp)")
    print(f"  Stride:   {w * 4} bytes/row")
    print(f"  Size:     {len(buf):,} bytes")
    print(f"  Output:   {dst}")


if __name__ == "__main__":
    # Usage: python scripts/convert_xr24.py [input.png] [output.bin]
    # With no arguments, regenerate assets/egos_logo.bin from assets/egos.png.
    inp = sys.argv[1] if len(sys.argv) > 1 else str(DEFAULT_INPUT)
    out = sys.argv[2] if len(sys.argv) > 2 else str(DEFAULT_OUTPUT)
    png_to_xr24(inp, out)
