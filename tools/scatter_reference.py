#!/usr/bin/env python3
"""Decode the pinned v1.28 scatter data and inventory application-template changes.

This host translation is independent of the ARM C implementation and emulator.
It never changes firmware or source assets. Output files are evidence artifacts.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct

ROOT = Path(__file__).resolve().parents[1]


def decode(stream):
    position = 0
    output = bytearray()
    def byte():
        nonlocal position
        if position >= len(stream):
            raise ValueError("Truncated scatter token")
        value = stream[position]
        position += 1
        return value
    while position < len(stream):
        control = byte()
        literals = control & 3
        if not literals: literals = byte() + 3
        count = control >> 4
        if count == 15: count += byte()
        for _ in range(literals - 1): output.append(byte())
        if count:
            distance = byte()
            high = (control >> 2) & 3
            if high == 3: high = byte()
            distance += high << 8
            if distance == 0 or distance > len(output):
                raise ValueError("Invalid scatter back-reference")
            for _ in range(count + 2): output.append(output[-distance])
    return bytes(output)


def stock_data():
    manifest = json.loads((ROOT / "reference/v128.json").read_text())
    meta = manifest["image"]
    blob = (ROOT / meta["path"]).read_bytes()
    if len(blob) != meta["size"] or hashlib.sha256(blob).hexdigest() != meta["sha256"]:
        raise ValueError("Stock reference identity mismatch")
    base = int(meta["base"], 0)
    entry = 0x08037a88
    offset, flags_size, destination = struct.unpack_from("<3I", blob, entry - base)
    assert (offset, flags_size, destination) == (0x710, 0xcc6, 0x20000000)
    start = entry + offset
    compressed = blob[start - base:start - base + (flags_size >> 1)]
    data = decode(compressed)
    assert len(data) == 0x1e22
    # Two bytes before the zero-init region are untouched by stock startup.
    # Earlier emulator dumps included zeros there because mapped RAM was zero.
    assert hashlib.sha256(data + b"\0\0").hexdigest() == "eded685ba51a39bfad808fe42bbfef4df41ac079135e3c7e8019bf8a2ab2776d"
    return data, compressed, start


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, default=ROOT / "build/reconstruction")
    args = parser.parse_args()
    data, compressed, start = stock_data()
    template = (ROOT / "src/stock_sram_init.bin").read_bytes()
    assert len(template) == len(data) + 2 and template[-2:] == b"\0\0"
    padded = data + b"\0\0"
    changes = []
    for offset in range(0, len(data), 4):
        original = struct.unpack_from("<I", padded, offset)[0]
        actual = struct.unpack_from("<I", template, offset)[0]
        if original != actual:
            # Record exactly what the earlier import scrubbed, rather than
            # silently accepting arbitrary edits as pointer relocations.
            assert 0x080274e8 <= original <= 0x080408ff and actual == 0
            changes.append({"sram_address": f"0x{0x20000000 + offset:08x}",
                            "stock_value": f"0x{original:08x}",
                            "application_template_value": "0x00000000",
                            "status": "scrubbed; requires named relocation audit"})
    report = {
        "compressed_start": f"0x{start:08x}",
        "compressed_bytes": len(compressed),
        "compressed_sha256": hashlib.sha256(compressed).hexdigest(),
        "initialized_start": "0x20000000", "initialized_bytes": len(data),
        "initialized_sha256": hashlib.sha256(data).hexdigest(),
        "untouched_gap": {"start": "0x20001e22", "bytes": 2,
                          "application_template": "forces zero"},
        "zero_start": "0x20001e24", "zero_bytes": 0x1ce4,
        "zero_end_exclusive": "0x20003b08",
        "template_changes": changes,
    }
    args.output_dir.mkdir(parents=True, exist_ok=True)
    (args.output_dir / "stock-initialized-data.bin").write_bytes(data)
    (args.output_dir / "stock-scatter.bin").write_bytes(compressed)
    (args.output_dir / "scatter-inventory.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"Scatter data: {len(compressed)} compressed -> {len(data)} initialized bytes; "
          f"{len(changes)} scrubbed pointer words require relocation audit")


if __name__ == "__main__":
    main()
