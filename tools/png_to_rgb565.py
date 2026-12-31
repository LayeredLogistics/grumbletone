#!/usr/bin/python3
"""Convert Direction A face PNGs to RGB565 C arrays."""

from __future__ import annotations

import sys
from pathlib import Path

from PIL import Image

FRAMES = [
    ("kFaceNeutral", "dirA_neutral_128.png"),
    ("kFaceTalking", "exprA_happy_talking_128.png"),
    ("kFaceSurprised", "exprA_surprised_128.png"),
    ("kFaceFedUp", "exprA_fed_up_128.png"),
    ("kFaceError", "exprA_error_128.png"),
]


def rgb565(r: int, g: int, b: int) -> int:
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def emit_array(name: str, pixels: list[int]) -> str:
    lines = [f"const uint16_t {name}[16384] = {{"]
    for i in range(0, len(pixels), 12):
        chunk = ", ".join(f"0x{value:04x}" for value in pixels[i : i + 12])
        lines.append(f"    {chunk},")
    lines.append("};")
    return "\n".join(lines)


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: png_to_rgb565.py ART_DIR OUT_DIR", file=sys.stderr)
        return 2
    art = Path(sys.argv[1])
    out = Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)

    arrays = []
    for name, filename in FRAMES:
        image = Image.open(art / filename).convert("RGB")
        if image.size != (128, 128):
            raise SystemExit(f"{filename} is {image.size}, expected 128x128")
        pixels = [rgb565(r, g, b) for r, g, b in image.getdata()]
        arrays.append(emit_array(name, pixels))

    header = """#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
extern const uint16_t kFaceNeutral[16384];
extern const uint16_t kFaceTalking[16384];
extern const uint16_t kFaceSurprised[16384];
extern const uint16_t kFaceFedUp[16384];
extern const uint16_t kFaceError[16384];
#ifdef __cplusplus
}
#endif
"""
    source = '#include "face_art.h"\n\n' + "\n\n".join(arrays) + "\n"
    (out / "face_art.h").write_text(header)
    (out / "face_art.cc").write_text(source)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
