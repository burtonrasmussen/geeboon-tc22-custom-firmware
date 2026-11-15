#!/usr/bin/env python3
"""Record and check the tree/image state that passed the full `make verify`.

The full matrix is a release gate, not an inner-loop tool. After a passing run
the Makefile calls `verify_stamp.py --write`; `make verify-check` then answers
"does this working tree still correspond to that gate?" without rerunning it.

Checks are categorized so a tooling-only edit does not look like a firmware
change:

  images            built .bin files (hash mismatch = do not flash)
  firmware_inputs   src/, reconstruction/, tc22_app.ld (change = reverify)
  build_config      Makefile (warn: targets/flags may have moved)
  reference         reference/, firmware/stock (pinned evidence)
  test_tooling      tests/, tools/ (rerun affected tests, image unaffected)
"""

import argparse
import hashlib
import json
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
STAMP = ROOT / "build" / "verify.stamp"
IMAGES = ("build/tc22_fw.bin", "build/tc22_fw_dryrun.bin")

CATEGORIES = {
    "firmware_inputs": ("src", "reconstruction", "tc22_app.ld"),
    "build_config": ("Makefile",),
    "reference": ("reference", "firmware/stock"),
    "test_tooling": ("tests", "tools"),
}

EXCLUDE_PARTS = {"__pycache__", "toolchain", "pip-cache", "uv-cache", "uv-python", "bin"}
EXCLUDE_SUFFIXES = {".pyc", ".pyo", ".o"}


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def iter_files(entry):
    path = ROOT / entry
    if not path.exists():
        return
    if path.is_file():
        yield path
        return
    for candidate in sorted(path.rglob("*")):
        if not candidate.is_file():
            continue
        rel = candidate.relative_to(ROOT)
        if any(part in EXCLUDE_PARTS for part in rel.parts):
            continue
        if candidate.suffix in EXCLUDE_SUFFIXES:
            continue
        yield candidate


def category_snapshot(entries):
    return {
        path.relative_to(ROOT).as_posix(): {
            "sha256": sha256(path),
            "size": path.stat().st_size,
        }
        for entry in entries
        for path in iter_files(entry)
    }


def image_snapshot():
    result = {}
    for rel in IMAGES:
        path = ROOT / rel
        result[rel] = (
            {"sha256": sha256(path), "size": path.stat().st_size} if path.exists() else None
        )
    return result


def snapshot():
    return {
        "written": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "git_head": subprocess.run(
            ["git", "rev-parse", "HEAD"], cwd=ROOT, capture_output=True, text=True
        ).stdout.strip(),
        "git_dirty": [
            line for line in subprocess.run(
                ["git", "status", "--porcelain"], cwd=ROOT, capture_output=True, text=True
            ).stdout.splitlines() if line
        ],
        "images": image_snapshot(),
        "categories": {
            name: category_snapshot(entries) for name, entries in CATEGORIES.items()
        },
    }


def compare(old, new):
    """Return {category: [(path, kind)]} plus image changes."""
    report = {}
    for name in CATEGORIES:
        old_cat = old.get("categories", {}).get(name, {})
        new_cat = new.get("categories", {}).get(name, {})
        changes = []
        for path in sorted(set(old_cat) | set(new_cat)):
            if old_cat.get(path) != new_cat.get(path):
                if path not in old_cat:
                    changes.append((path, "added"))
                elif path not in new_cat:
                    changes.append((path, "removed"))
                else:
                    changes.append((path, "modified"))
        report[name] = changes
    image_changes = [
        rel for rel in IMAGES if old.get("images", {}).get(rel) != new.get("images", {}).get(rel)
    ]
    return report, image_changes


def check(brief=False):
    if not STAMP.exists():
        print("verify stamp: MISSING - no full `make verify` recorded in build/verify.stamp")
        return 1
    old = json.loads(STAMP.read_text())
    report, image_changes = compare(old, snapshot())

    firmware = report["firmware_inputs"]
    build = report["build_config"]
    reference = report["reference"]
    tooling = report["test_tooling"]

    if brief:
        if image_changes or firmware:
            print(f"verify stamp: STALE - images changed={len(image_changes)}, "
                  f"firmware inputs changed={len(firmware)}; rerun `make verify` before flashing")
            return 1
        if build:
            print(f"verify stamp: OK for firmware/images (Makefile changed: {len(build)}); "
                  f"last full verify {old.get('written', '?')}")
            return 0
        print(f"verify stamp: OK (last full verify {old.get('written', '?')}, "
              f"images unchanged, tooling changes={len(tooling)})")
        return 0

    print(f"verify stamp: {old.get('written', '?')}  git {old.get('git_head', '?')[:12]}")
    for rel, info in (old.get("images") or {}).items():
        if info:
            print(f"  image {rel}: {info['size']} bytes sha256 {info['sha256']}")
    status = 0
    labels = {
        "images": image_changes,
        "firmware_inputs": firmware,
        "build_config": build,
        "reference": reference,
        "test_tooling": tooling,
    }
    for name, changes in labels.items():
        if not changes:
            print(f"  {name:16s}: unchanged")
            continue
        if name in ("images", "firmware_inputs"):
            status = 1
            verdict = "CHANGED - rerun make verify"
        elif name == "build_config":
            verdict = "changed - check build rules; rebuild+verify if flags moved"
        else:
            verdict = "changed - rerun the affected tests (image unaffected)"
        print(f"  {name:16s}: {verdict}")
        for item in changes[:12]:
            if isinstance(item, tuple):
                print(f"      {item[1]:9s} {item[0]}")
            else:
                print(f"      changed   {item}")
        if len(changes) > 12:
            print(f"      ... {len(changes) - 12} more")
    if status == 0:
        print("verify stamp: images and firmware inputs match the recorded full verify")
    return status


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write", action="store_true", help="record the current state")
    parser.add_argument("--check", action="store_true", help="compare against the stamp")
    parser.add_argument("--brief", action="store_true", help="one-line summary for make status")
    parser.add_argument("--note", default="", help="optional note stored with the stamp")
    args = parser.parse_args()
    if not args.write and not args.check:
        parser.error("choose --write or --check")
    if args.write:
        data = snapshot()
        if args.note:
            data["note"] = args.note
        STAMP.parent.mkdir(parents=True, exist_ok=True)
        STAMP.write_text(json.dumps(data, indent=1) + "\n")
        print(f"verify stamp written: build/verify.stamp ({len(data['categories']['firmware_inputs'])} "
              f"firmware inputs, {len(data['categories']['test_tooling'])} test/tool files)")
        return 0
    return check(brief=args.brief)


if __name__ == "__main__":
    sys.exit(main())
