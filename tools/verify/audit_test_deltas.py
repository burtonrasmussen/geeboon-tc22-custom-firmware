#!/usr/bin/env python3
"""Pre-change audit for the intentional v1.31 deltas.

Run this before editing a shared default, the displayed version, a menu label or
a screen that the parity suite compares against stock. It reports every place a
v1.28 assumption is encoded so the affected tests can be updated and run
individually instead of discovering them one full-suite run at a time.

Advisory by default; pass --fail to make any finding exit non-zero.
"""

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests"))
from v131_deltas import (  # noqa: E402
    V131_INIT_BYTE_DELTAS,
    V131_ITEM_VIS_DELTAS,
    V131_SETTINGS_DELTAS,
    V131_STRING_DELTAS,
    V131_VERSION_LITERALS,
)

TEST_GLOBS = ("tests/*.py",)
SKIP_FILES = {"tests/v131_deltas.py"}

# Numeric/structural assumptions that usually accompany an intentional delta.
ADDRESS_PATTERNS = (
    r"0x20000440",
    r"0x20000443",
    r"ADDR_SETTINGS\s*\+\s*0x1[03]",
    r"SETTINGS\s*\+\s*0x1[03]",
    r"0x0800B800",
    r"0x080322B8",
    r"Settings_ResetDefaults",
)

# Stock labels distinctive enough to be worth grepping in tests (long or typo'd).
LABEL_PREFIXES = ("Scalding Pprotection", "DebugInf", "Control_Zone", "Max_Out",
                  "PID_Freq", "PDST Value", "Set Sleep Temp.", "Offset Temp.",
                  "Delay Sleep Time", "Delay Shut Time", "Peak power",
                  "Temp Level Enable", "Temp level value", "Min input voltage",
                  "Display Temp. Mode", "Shut wake up", "Buzzer volume",
                  "LCD brightness", "Station", "Restore", "Set max temp",
                  "Set min temp", "Set temp step", "DTC Enable", "DTC Inter",
                  "DTC Min Temp", "DTC Max Temp", "DTC Ratio")


def screen_delta_count():
    text = (ROOT / "tests/verify_screens_parity.py").read_text()
    match = re.search(r"V131_INTENTIONAL_DELTAS\s*=\s*\((.*?)\)", text, re.S)
    if not match:
        return 0
    return len(re.findall(r'"[^"]+"', match.group(1)))


def relocated_string_hits():
    reference = json.loads((ROOT / "reference/v128-data-relocations.json").read_text())
    hits = {}
    for record in reference["relocations"]:
        if record["kind"] != "string":
            continue
        stock_bytes = bytes.fromhex(record["bytes_hex"])
        replacement = V131_STRING_DELTAS.get(stock_bytes)
        if replacement is not None:
            hits[int(record["sram_address"], 0)] = (stock_bytes, replacement)
    return hits


def scan_tests(args):
    findings = []
    patterns = list(ADDRESS_PATTERNS) + [re.escape(v) for v in V131_VERSION_LITERALS]
    patterns += [re.escape(label) for label in LABEL_PREFIXES]
    regex = re.compile("|".join(patterns))
    for pattern in TEST_GLOBS:
        for path in sorted(ROOT.glob(pattern)):
            rel = path.relative_to(ROOT).as_posix()
            if rel in SKIP_FILES:
                continue
            for lineno, line in enumerate(path.read_text(errors="replace").splitlines(), 1):
                if regex.search(line):
                    findings.append((rel, lineno, line.strip()))
    return findings


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fail", action="store_true", help="exit non-zero on any finding")
    args = parser.parse_args()

    print("Intentional v1.31 deltas (tests/v131_deltas.py)")
    print(f"  relocated menu strings : {len(V131_STRING_DELTAS)}")
    print(f"  inline unit bytes      : {len(V131_INIT_BYTE_DELTAS)}")
    print(f"  menu vis pointers      : {len(V131_ITEM_VIS_DELTAS)}")
    settings = ", ".join(
        f"+{off:#04x} {stock if stock is None else hex(stock)} -> {new:#x}"
        for off, (stock, new) in sorted(V131_SETTINGS_DELTAS.items())
    )
    print(f"  settings bytes        : {settings}")
    print(f"  screen-parity deltas  : {screen_delta_count()} cases in verify_screens_parity.py")

    relocated = relocated_string_hits()
    missing = set(V131_STRING_DELTAS) - {s for s, _ in relocated.values()}
    print(f"\nreference/v128-data-relocations.json: {len(relocated)} relocated strings "
          f"map to v1.31 labels")
    if missing:
        print("  WARNING: table entries with no relocated record:")
        for stock in sorted(missing):
            print(f"    {stock!r}")
    print("  These are validated by tests/test_data_relocations.py and tests/test_reset_images.py.")

    findings = scan_tests(args)
    print(f"\nTest assumptions to review ({len(findings)} hits):")
    if not findings:
        print("  none")
    current_file = None
    for rel, lineno, text in findings:
        if rel != current_file:
            print(f"  {rel}")
            current_file = rel
        print(f"    {lineno:5d}  {text[:150]}")

    print("\nChecklist")
    print("  [ ] Add/update the label in tests/v131_deltas.py and the screen delta list.")
    print("  [ ] Update the listed test assumptions (settings offsets, version text).")
    print("  [ ] Run only the affected files: make test-one T=<file>")
    print("  [ ] Validate any new screen skip-list entry individually before the full suite:")
    print("      python tests/verify_screens_parity.py <case>")
    return 1 if (args.fail and findings) else 0


if __name__ == "__main__":
    sys.exit(main())
