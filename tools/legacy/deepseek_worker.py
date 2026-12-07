#!/usr/bin/env python3
"""
Parallel DeepSeek Worker & Disassembly Audit Dispatcher for TC22 v1.28 Reconstruction.

Supports:
1. Direct prompt / file context queries to `deepseek-chat` or `deepseek-reasoner`.
2. Automated Thumb-2 disassembly extraction from `firmware/stock/TC24_TC22_1.28_20260509.bin`
   (including literal pool resolution) paired with C source files for 1-for-1 parity audits.
3. Concurrent batch execution across multiple tasks and automatic logging to `docs/AGENT_SYNC.md`.
"""

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
from datetime import datetime
import json
import os
from pathlib import Path
import struct
import sys
import urllib.error
import urllib.request

from capstone import CS_ARCH_ARM, CS_MODE_MCLASS, CS_MODE_THUMB, Cs

ROOT = Path(__file__).resolve().parent.parent
STOCK_BIN = ROOT / "firmware" / "stock" / "TC24_TC22_1.28_20260509.bin"
FLASH_BASE = 0x0800C000
ENV_FILE = ROOT / ".env"
SYNC_FILE = ROOT / "docs" / "AGENT_SYNC.md"


def load_api_key() -> str:
    if "DEEPSEEK_API_KEY" in os.environ and os.environ["DEEPSEEK_API_KEY"].strip():
        return os.environ["DEEPSEEK_API_KEY"].strip()
    if ENV_FILE.exists():
        for line in ENV_FILE.read_text().splitlines():
            line = line.strip()
            if line.startswith("DEEPSEEK_API_KEY="):
                return line.split("=", 1)[1].strip().strip('"').strip("'")
    raise RuntimeError(f"DEEPSEEK_API_KEY not found in environment or {ENV_FILE}")


def disassemble_stock_range(start_addr: int, end_addr: int) -> str:
    """Disassemble a stock flash range [start_addr, end_addr) with literal pool annotations."""
    blob = STOCK_BIN.read_bytes()
    start_off = start_addr - FLASH_BASE
    end_off = end_addr - FLASH_BASE
    if start_off < 0 or end_off > len(blob) or start_off >= end_off:
        raise ValueError(f"Invalid stock address range: 0x{start_addr:08X}..0x{end_addr:08X}")

    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB | CS_MODE_MCLASS)
    md.detail = True
    code = blob[start_off:end_off]

    lines = [f"; Stock disassembly 0x{start_addr:08X} .. 0x{end_addr:08X} ({end_addr - start_addr} bytes)"]
    for insn in md.disasm(code, start_addr):
        raw_hex = " ".join(f"{b:02x}" for b in insn.bytes)
        comment = ""
        # Annotate PC-relative LDR literal loads
        if insn.mnemonic.startswith("ldr") and "[pc," in insn.op_str:
            try:
                imm_part = insn.op_str.split("[pc,")[1].split("]")[0].strip()
                disp = int(imm_part.lstrip("#"), 0)
                lit_addr = ((insn.address + 4) & ~3) + disp
                lit_off = lit_addr - FLASH_BASE
                if 0 <= lit_off <= len(blob) - 4:
                    val = struct.unpack_from("<I", blob, lit_off)[0]
                    comment = f"  ; [0x{lit_addr:08X}] = 0x{val:08X} ({val})"
            except Exception:
                pass
        lines.append(f"0x{insn.address:08X}: {raw_hex:<12} {insn.mnemonic:<10} {insn.op_str}{comment}")
    return "\n".join(lines)


def call_deepseek(
    prompt: str,
    system_prompt: str = (
        "You are a precision ARM Cortex-M3 (GD32F303 / STM32F10x) reverse-engineering and C parity audit agent "
        "working on the TC22 v1.28 firmware reconstruction. Analyze Thumb-2 disassembly and C code with "
        "instruction-level rigor. Report exact addresses, register values, struct offsets, magic division constants, "
        "signed/unsigned extensions, and MMIO ordering."
    ),
    model: str = "deepseek-chat",
    temperature: float = 0.0,
    max_tokens: int = 8192,
    timeout: int = 180,
) -> dict:
    api_key = load_api_key()
    url = "https://api.deepseek.com/chat/completions"
    payload = {
        "model": model,
        "messages": [
            {"role": "system", "content": system_prompt},
            {"role": "user", "content": prompt},
        ],
        "temperature": temperature,
        "max_tokens": max_tokens,
    }
    req = urllib.request.Request(
        url,
        data=json.dumps(payload).encode("utf-8"),
        headers={
            "Content-Type": "application/json",
            "Authorization": f"Bearer {api_key}",
        },
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            body = json.loads(resp.read().decode("utf-8"))
            choice = body["choices"][0]["message"]
            return {
                "ok": True,
                "model": body.get("model", model),
                "content": choice.get("content", ""),
                "reasoning_content": choice.get("reasoning_content", ""),
                "usage": body.get("usage", {}),
            }
    except urllib.error.HTTPError as e:
        err_body = e.read().decode("utf-8", errors="replace")
        return {"ok": False, "error": f"HTTP {e.code}: {err_body}"}
    except Exception as e:
        return {"ok": False, "error": str(e)}


def build_audit_prompt(
    task_title: str,
    instructions: str,
    disasm_ranges: list[tuple[int, int]],
    c_files: list[str],
) -> str:
    parts = [f"# Audit Task: {task_title}\n\n{instructions}\n"]
    for start, end in disasm_ranges:
        parts.append(f"## Stock Disassembly (`0x{start:08X}..0x{end:08X}`)\n```asm\n{disassemble_stock_range(start, end)}\n```\n")
    for c_path_str in c_files:
        c_path = ROOT / c_path_str
        if c_path.exists():
            parts.append(f"## Reconstructed C File (`{c_path_str}`)\n```c\n{c_path.read_text()}\n```\n")
    return "\n".join(parts)


def append_to_sync_file(title: str, model: str, content: str, usage: dict) -> None:
    if not SYNC_FILE.exists():
        return
    stamp = datetime.now().strftime("%Y-%m-%d %H:%M:%S")
    tok_info = f"prompt={usage.get('prompt_tokens', '?')}, completion={usage.get('completion_tokens', '?')}"
    entry = (
        f"\n### [{stamp}] {title} (`{model}`, {tok_info})\n\n"
        f"{content.strip()}\n\n---\n"
    )
    with SYNC_FILE.open("a", encoding="utf-8") as f:
        f.write(entry)


def main() -> int:
    parser = argparse.ArgumentParser(description="DeepSeek worker for TC22 v1.28 parity audits.")
    parser.add_argument("--model", default="deepseek-chat", help="deepseek-chat or deepseek-reasoner")
    parser.add_argument("--title", default="Ad-hoc Query", help="Title for AGENT_SYNC.md log")
    parser.add_argument("--prompt", default="", help="Prompt string")
    parser.add_argument("--prompt-file", default="", help="Read prompt from file")
    parser.add_argument(
        "--disasm",
        action="append",
        default=[],
        help="Stock address range START:END in hex (e.g. 0x08032000:0x08032270). Can be passed multiple times.",
    )
    parser.add_argument(
        "--c-file",
        action="append",
        default=[],
        help="Relative path to C source/header file to attach. Can be passed multiple times.",
    )
    parser.add_argument("--out", default="", help="Optional output file path for the response")
    parser.add_argument("--no-sync-log", action="store_true", help="Do not append output to docs/AGENT_SYNC.md")
    parser.add_argument("--batch-json", default="", help="Run a batch of tasks defined in a JSON file in parallel")
    parser.add_argument("--workers", type=int, default=4, help="Max parallel workers for --batch-json")
    args = parser.parse_args()

    if args.batch_json:
        batch_tasks = json.loads(Path(args.batch_json).read_text())
        results = {}
        with ThreadPoolExecutor(max_workers=args.workers) as pool:
            fut_map = {}
            for task in batch_tasks:
                t_id = task["id"]
                t_title = task.get("title", t_id)
                t_model = task.get("model", args.model)
                t_ranges = [(int(r[0], 0), int(r[1], 0)) for r in task.get("disasm", [])]
                t_cfiles = task.get("c_files", [])
                full_prompt = build_audit_prompt(t_title, task["prompt"], t_ranges, t_cfiles)
                fut = pool.submit(call_deepseek, full_prompt, model=t_model, timeout=task.get("timeout", 180))
                fut_map[fut] = (t_id, t_title, t_model, task.get("out"))

            for fut in as_completed(fut_map):
                t_id, t_title, t_model, t_out = fut_map[fut]
                res = fut.result()
                results[t_id] = res
                if res["ok"]:
                    print(f"[OK] {t_id} ({t_title}) - tokens: {res['usage']}")
                    if t_out:
                        Path(t_out).write_text(res["content"], encoding="utf-8")
                    if not args.no_sync_log:
                        append_to_sync_file(f"{t_id}: {t_title}", res["model"], res["content"], res["usage"])
                else:
                    print(f"[ERR] {t_id}: {res['error']}", file=sys.stderr)
        if args.out:
            Path(args.out).write_text(json.dumps(results, indent=2), encoding="utf-8")
        return 0 if all(r["ok"] for r in results.values()) else 1

    prompt_text = args.prompt
    if args.prompt_file:
        prompt_text = Path(args.prompt_file).read_text()

    ranges = []
    for r in args.disasm:
        s_str, e_str = r.split(":")
        ranges.append((int(s_str, 0), int(e_str, 0)))

    full_prompt = build_audit_prompt(args.title, prompt_text, ranges, args.c_file)
    res = call_deepseek(full_prompt, model=args.model)
    if not res["ok"]:
        print(f"DeepSeek API Error: {res['error']}", file=sys.stderr)
        return 1

    if args.out:
        Path(args.out).write_text(res["content"], encoding="utf-8")
    if not args.no_sync_log:
        append_to_sync_file(args.title, res["model"], res["content"], res["usage"])

    print(res["content"])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
