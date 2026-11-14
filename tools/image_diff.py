#!/usr/bin/env python3
"""Account for every byte of a reconstructed image against the stock v1.28 ROM.

This is a reporting tool, not a parity gate: differing source/compiler bytes are
expected until the reconstruction is exact. The important checks are identity of
the stock reference, image length, and the trailing asset partitions.
"""
import argparse
import hashlib
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
APP_BASE = 0x0800C000
STYLE_BASE = 0x08040900
BG_BASE = 0x08040A00
IMAGE_END = 0x08066200


def load_reference():
    meta = json.loads((ROOT / "reference/v128.json").read_text())["image"]
    stock = (ROOT / meta["path"]).read_bytes()
    if len(stock) != meta["size"] or hashlib.sha256(stock).hexdigest() != meta["sha256"]:
        raise SystemExit("Stock reference identity mismatch")
    return stock


def nm_symbols(elf):
    nm = ROOT / "tools/toolchain/gcc-arm-none-eabi-9-2019-q4-major/bin/arm-none-eabi-nm"
    out = {}
    for line in __import__("subprocess").check_output([str(nm), "-n", str(elf)], text=True).splitlines():
        parts = line.split()
        if len(parts) == 3:
            out[parts[2]] = int(parts[0], 16)
    return out


def diff_ranges(a, b, start, limit=16):
    ranges = []
    run_start = None
    for i in range(len(a)):
        different = a[i] != b[i]
        if different and run_start is None:
            run_start = i
        elif not different and run_start is not None:
            ranges.append([start + run_start, start + i])
            run_start = None
            if len(ranges) >= limit:
                return ranges
    if run_start is not None:
        ranges.append([start + run_start, start + len(a)])
    return ranges


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--image", type=Path, default=ROOT / "build/tc22_fw.bin")
    ap.add_argument("--elf", type=Path, default=ROOT / "build/tc22_fw.elf")
    ap.add_argument("--output", type=Path, default=ROOT / "build/reconstruction/image-diff.json")
    args = ap.parse_args()

    stock = load_reference()
    image = args.image.read_bytes()
    symbols = nm_symbols(args.elf)
    etext = symbols["_etext"]
    regions = [
        ("vectors", APP_BASE, 0x0800C130),
        ("stock_assets", 0x0800C130, 0x08028B68),
        ("reconstructed_code", 0x08028B68, etext),
        ("stock_padding", etext, STYLE_BASE),
        ("style", STYLE_BASE, BG_BASE),
        ("background", BG_BASE, IMAGE_END),
    ]
    report = {
        "image": str(args.image),
        "image_bytes": len(image),
        "image_sha256": hashlib.sha256(image).hexdigest(),
        "stock_bytes": len(stock),
        "stock_sha256": hashlib.sha256(stock).hexdigest(),
        "image_end_exclusive": f"0x{APP_BASE + len(image):08x}",
        "_etext": f"0x{etext:08x}",
        "regions": [],
    }
    total_same = 0
    for name, start, end in regions:
        a = stock[start - APP_BASE:end - APP_BASE]
        b = image[start - APP_BASE:end - APP_BASE]
        same = sum(x == y for x, y in zip(a, b))
        total_same += same
        report["regions"].append({
            "name": name,
            "start": f"0x{start:08x}",
            "end_exclusive": f"0x{end:08x}",
            "bytes": len(a),
            "identical": same,
            "different": len(a) - same,
            "first_differences": diff_ranges(a, b, start),
        })
    report["identical_bytes"] = total_same
    report["different_bytes"] = len(stock) - total_same
    report["identical_fraction"] = total_same / len(stock)
    if len(image) != len(stock):
        raise SystemExit(f"Image length {len(image)} != stock {len(stock)}")
    for region in report["regions"]:
        if region["name"] in ("style", "background") and region["different"]:
            raise SystemExit(f"Trailing asset mismatch in {region['name']}")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n")
    print(f"{len(image):,} bytes, {total_same:,} identical ({total_same/len(stock)*100:.2f}%), "
          f"{len(stock)-total_same:,} different")
    for region in report["regions"]:
        print(f"  {region['name']:20s} {region['start']}..{region['end_exclusive']} "
              f"{region['identical']:6d}/{region['bytes']:6d} identical")


if __name__ == "__main__":
    main()
