#!/usr/bin/env python3
"""
Extract ROM fonts/bitmaps (0x0800C150..0x08028B67) and strings/rodata
(0x08039000..0x080400FF) from the stock TC22 v1.28 binary into C arrays.
"""
import argparse
from pathlib import Path

BASE_ADDR = 0x0800C000

def emit_array(f, name, blob):
    f.write(f"const unsigned char {name}[{len(blob)}] = {{\n")
    for i in range(0, len(blob), 16):
        chunk = ", ".join(f"0x{b:02x}" for b in blob[i:i+16])
        f.write(f"    {chunk},\n")
    f.write("};\n\n")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("stock_bin", type=Path)
    ap.add_argument("-o", "--out", type=Path, default=Path("build/rom_assets.c"))
    args = ap.parse_args()

    data = args.stock_bin.read_bytes()
    fonts = data[0x0800C150 - BASE_ADDR : 0x08028B68 - BASE_ADDR]
    rodata = data[0x08039000 - BASE_ADDR : 0x08040100 - BASE_ADDR]

    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("w") as f:
        f.write("/* Auto-generated from stock TC22 v1.28 binary */\n\n")
        emit_array(f, "tc22_rom_fonts_and_bitmaps", fonts)
        emit_array(f, "tc22_rom_strings_and_rodata", rodata)
    print(f"Wrote {args.out} (fonts={len(fonts)} B, rodata={len(rodata)} B)")

if __name__ == "__main__":
    main()
