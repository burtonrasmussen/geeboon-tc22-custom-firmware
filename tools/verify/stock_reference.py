#!/usr/bin/env python3
"""Pin the reference and emit reproducible, bounded disassembly evidence.

Reads the stock image; never patches, flashes or executes hardware operations.
Run from any directory. Capstone is needed only when --output-dir is supplied.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct

ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path)
    args = parser.parse_args()
    manifest = json.loads((ROOT / "reference/v128.json").read_text())
    meta = manifest["image"]
    blob = (ROOT / meta["path"]).read_bytes()
    digest = hashlib.sha256(blob).hexdigest()
    if len(blob) != meta["size"] or digest != meta["sha256"]:
        raise SystemExit("FAIL: stock image size/hash differs from pinned v1.28")
    base = int(meta["base"], 0)
    def word(address):
        return struct.unpack_from("<I", blob, address - base)[0]
    for name, index in {"initial_sp": 0, "reset": 1, "hardfault": 3, "svc": 11,
                        "pendsv": 14, "systick": 15}.items():
        if word(base + index * 4) != int(manifest["vectors"][name], 0):
            raise SystemExit(f"FAIL: vector {name}")
    for literal in manifest["literal_words"]:
        if word(int(literal["address"], 0)) != int(literal["value"], 0):
            raise SystemExit(f"FAIL: literal {literal['address']}")
    print(f"Pinned stock v1.28: {len(blob)} bytes, SHA-256 {digest}")
    print("Verified reset/core vectors and runtime/clock literals.")
    if args.output_dir:
        from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB, CS_MODE_MCLASS
        disassembler = Cs(CS_ARCH_ARM, CS_MODE_THUMB | CS_MODE_MCLASS)
        lines = [f"Stock v1.28 SHA-256: {digest}",
                 "Exclusive-end code ranges; literal pools listed separately.", ""]
        inventory = []
        for routine in manifest["routines"]:
            start, end = int(routine["start"], 0), int(routine["end"], 0)
            if not base <= start < end <= base + len(blob):
                raise SystemExit(f"FAIL: invalid range {routine['name']}")
            code = blob[start - base:end - base]
            lines.append(f"{routine['name']} [{start:#010x}, {end:#010x})")
            decoded = 0
            for instruction in disassembler.disasm(code, start):
                decoded += instruction.size
                lines.append(f"  {instruction.address:08x}  {instruction.bytes.hex():<10} "
                             f"{instruction.mnemonic:<10} {instruction.op_str}")
            if decoded != len(code):
                raise SystemExit(f"FAIL: undecoded bytes in {routine['name']}")
            lines.append("")
            inventory.append({**routine, "bytes": len(code),
                              "sha256": hashlib.sha256(code).hexdigest()})
        for literal in manifest["literal_words"]:
            lines.append(f"{literal['address']}: {literal['value']}  {literal['meaning']}")
        args.output_dir.mkdir(parents=True, exist_ok=True)
        (args.output_dir / "runtime-disassembly.txt").write_text("\n".join(lines) + "\n")
        (args.output_dir / "runtime-inventory.json").write_text(
            json.dumps({"reference_sha256": digest, "routines": inventory}, indent=2) + "\n")
        print(f"Wrote {len(inventory)} bounded routines to {args.output_dir}")


if __name__ == "__main__":
    main()
