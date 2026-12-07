#!/usr/bin/env python3
"""Reproducible binary patcher for Geeboon TC22/HC24 v1.28 firmware."""

import argparse
import struct
from pathlib import Path

BASE_ADDR = 0x0800C000

# 0x08029DD0..0x08029DD9 (file offset 0x1DDD0):
#   movw r0, #0x12b  (40 f2 2b 10) -> movs r0, #0x14; nop (14 20 00 bf)
#   mov  r5, r1      (0d 46)       -> unchanged
#   sub.w r0, r0, sb (a0 eb 09 00) -> add.w r0, r0, sb    (00 eb 09 00)
SCROLL_OFF = 0x08029DD0 - BASE_ADDR
SCROLL_ORIG = bytes.fromhex("40f22b100d46a0eb0900")
SCROLL_PATCH = bytes.fromhex("142000bf0d4600eb0900")

# 0x08037336 (file offset 0x2B336):
#   movs r7, #0x1c (AppVER minor = 28) -> movs r7, #minor
APPVER_MINOR_OFF = 0x08037336 - BASE_ADDR
APPVER_ORIG = bytes.fromhex("1c27")

# Decluttered Graph Theme patch sites
DECLUTTER_BG_OFF = 0x08029664 - BASE_ADDR
DECLUTTER_BG_ORIG = bytes.fromhex("46f2")  # movw r5, #0x630c

DECLUTTER_LBL_OFF = 0x08029880 - BASE_ADDR
DECLUTTER_LBL_ORIG = bytes.fromhex("0020")  # movs r0, #0

DECLUTTER_HDR_OFF = 0x08029BD2 - BASE_ADDR
DECLUTTER_HDR_ORIG = bytes.fromhex("fef7c9fffff7adf9")  # bl 0x8028b68; bl 0x8028f34

DECLUTTER_FUNC_ADDR = 0x08040100


def _enc_b16(src: int, dst: int) -> bytes:
    imm11 = (dst - (src + 4)) >> 1
    assert -1024 <= imm11 <= 1023
    return struct.pack("<H", 0xE000 | (imm11 & 0x7FF))


def _enc_b_cond(src: int, dst: int, cond: int) -> bytes:
    imm8 = (dst - (src + 4)) >> 1
    assert -128 <= imm8 <= 127
    return struct.pack("<H", 0xD000 | (cond << 8) | (imm8 & 0xFF))


def _enc_bl(src: int, dst: int) -> bytes:
    off = dst - (src + 4)
    s = (off >> 24) & 1
    i1 = (off >> 23) & 1
    i2 = (off >> 22) & 1
    j1 = (~(i1 ^ s)) & 1
    j2 = (~(i2 ^ s)) & 1
    hw1 = 0xF000 | (s << 10) | ((off >> 12) & 0x3FF)
    hw2 = 0xD000 | (j1 << 13) | (j2 << 11) | ((off >> 1) & 0x7FF)
    return struct.pack("<HH", hw1, hw2)


def _enc_movw(rd: int, imm16: int) -> bytes:
    i = (imm16 >> 11) & 1
    imm4 = (imm16 >> 12) & 0xF
    imm3 = (imm16 >> 8) & 0x7
    imm8 = imm16 & 0xFF
    return struct.pack("<HH", 0xF240 | (i << 10) | imm4, (imm3 << 12) | (rd << 8) | imm8)


def _enc_ldr_lit(rt: int, pc_addr: int, lit_addr: int) -> bytes:
    imm = lit_addr - ((pc_addr + 4) & ~3)
    assert 0 <= imm < 4096
    return struct.pack("<HH", 0xF8DF, (rt << 12) | imm)


def _enc_adr(rd: int, pc_addr: int, target_addr: int) -> bytes:
    imm = target_addr - ((pc_addr + 4) & ~3)
    assert 0 <= imm < 4096
    i = (imm >> 11) & 1
    imm3 = (imm >> 8) & 0x7
    imm8 = imm & 0xFF
    return struct.pack("<HH", 0xF20F | (i << 10), (imm3 << 12) | (rd << 8) | imm8)


def build_declutter_header_stub(base_addr: int = DECLUTTER_FUNC_ADDR) -> bytes:
    """Assemble Graph_DrawDeclutteredHeader() in Thumb-2 for 0x08040100."""
    buf = bytearray()
    fixups = []

    def pc() -> int:
        return base_addr + len(buf)

    def emit_h(*hws: int) -> None:
        for h in hws:
            buf.extend(struct.pack("<H", h))

    def emit_show_big(x: int, y: int, size: int, color: int, r0_from_sp: bool = True) -> None:
        if r0_from_sp:
            emit_h(0xA805)  # add r0, sp, #0x14
        emit_h(0x2100, 0x9104, 0x9103)  # movs r1, #0; str r1, [sp,#0x10]; str r1, [sp,#0xc]
        buf.extend(_enc_movw(2, color))
        emit_h(0x9202)                  # str r2, [sp, #8]
        emit_h(0x2200 | size, 0x9201, 0x9200, 0x23F0, 0x2200 | y)
        if x <= 255:
            emit_h(0x2100 | x)
        else:
            buf.extend(_enc_movw(1, x))
        buf.extend(_enc_bl(pc(), 0x0802A7D4))

    emit_h(0xB530, 0xB08D)  # push {r4, r5, lr}; sub sp, #0x34

    # Check error flags bit 0
    fixups.append((len(buf), "ldr_lit", (0, "addr_err")))
    buf.extend(b"\x00\x00\x00\x00")
    emit_h(0x7800, 0x07C0)
    fixups.append((len(buf), "b_cond", (0x4, "lbl_dash")))
    emit_h(0x0000)

    # Check GetToolState() == 2 && live_temp_c < 60.0f
    buf.extend(_enc_bl(pc(), 0x0802AD76))
    emit_h(0x2802)
    fixups.append((len(buf), "b_cond", (0x1, "lbl_chk_999")))
    emit_h(0x0000)
    fixups.append((len(buf), "ldr_lit", (0, "addr_temp")))
    buf.extend(b"\x00\x00\x00\x00")
    emit_h(0x6800)
    fixups.append((len(buf), "ldr_lit", (1, "flt_60")))
    buf.extend(b"\x00\x00\x00\x00")
    buf.extend(_enc_bl(pc(), 0x0802B6D8))
    fixups.append((len(buf), "b_cond", (0x2, "lbl_chk_999")))
    emit_h(0x0000)

    lbl_dash = pc()
    fixups.append((len(buf), "adr", (0, "str_dash")))
    buf.extend(b"\x00\x00\x00\x00")
    emit_show_big(6, 8, 80, 0xFFFF, r0_from_sp=False)
    fixups.append((len(buf), "adr", (0, "str_dash54")))
    buf.extend(b"\x00\x00\x00\x00")
    emit_show_big(26, 21, 54, 0xFFFF, r0_from_sp=False)
    fixups.append((len(buf), "b16", "lbl_draw_C"))
    emit_h(0x0000)

    lbl_chk_999 = pc()
    fixups.append((len(buf), "ldr_lit", (0, "addr_temp")))
    buf.extend(b"\x00\x00\x00\x00")
    emit_h(0x6800)
    fixups.append((len(buf), "ldr_lit", (1, "flt_999")))
    buf.extend(b"\x00\x00\x00\x00")
    buf.extend(_enc_bl(pc(), 0x0802B6FC))
    fixups.append((len(buf), "b_cond", (0x9, "lbl_999")))  # bls lbl_999 (r1 <= r0 => temp >= 999)
    emit_h(0x0000)

    buf.extend(_enc_bl(pc(), 0x0802B720))
    emit_h(0x2200)
    fixups.append((len(buf), "ldr_lit", (3, "dbl_half")))
    buf.extend(b"\x00\x00\x00\x00")
    buf.extend(_enc_bl(pc(), 0x0802B768))
    buf.extend(_enc_bl(pc(), 0x0802B8EC))
    emit_h(0xB282)
    fixups.append((len(buf), "adr", (1, "str_fmt3d")))
    buf.extend(b"\x00\x00\x00\x00")
    emit_h(0xA805)
    buf.extend(_enc_bl(pc(), 0x0802A0D8))
    fixups.append((len(buf), "b16", "lbl_draw_temp"))
    emit_h(0x0000)

    lbl_999 = pc()
    fixups.append((len(buf), "adr", (0, "str_999")))
    buf.extend(b"\x00\x00\x00\x00")
    fixups.append((len(buf), "b16", "lbl_draw_temp_r0"))
    emit_h(0x0000)

    lbl_draw_temp = pc()
    emit_h(0xA805)
    lbl_draw_temp_r0 = pc()
    emit_show_big(6, 8, 80, 0xFFFF, r0_from_sp=False)

    lbl_draw_C = pc()
    fixups.append((len(buf), "adr", (0, "str_C")))
    buf.extend(b"\x00\x00\x00\x00")
    emit_show_big(128, 52, 32, 0xFFFF, r0_from_sp=False)

    # Current Effective Power (Watts) at 0x20000E0E
    fixups.append((len(buf), "ldr_lit", (0, "addr_watts")))
    buf.extend(b"\x00\x00\x00\x00")
    emit_h(0x8802)
    fixups.append((len(buf), "adr", (1, "str_fmt3d")))
    buf.extend(b"\x00\x00\x00\x00")
    emit_h(0xA805)
    buf.extend(_enc_bl(pc(), 0x0802A0D8))
    emit_show_big(172, 8, 80, 0x07E0, r0_from_sp=True)

    fixups.append((len(buf), "adr", (0, "str_W")))
    buf.extend(b"\x00\x00\x00\x00")
    emit_show_big(294, 52, 32, 0x07E0, r0_from_sp=False)

    emit_h(0xB00D, 0xBD30)  # add sp, #0x34; pop {r4, r5, pc}
    while len(buf) % 4 != 0:
        emit_h(0xBF00)

    labels = {
        "lbl_dash": lbl_dash,
        "lbl_chk_999": lbl_chk_999,
        "lbl_999": lbl_999,
        "lbl_draw_temp": lbl_draw_temp,
        "lbl_draw_temp_r0": lbl_draw_temp_r0,
        "lbl_draw_C": lbl_draw_C,
    }
    for name, val in (
        ("addr_err", 0x20000E9E),
        ("addr_temp", 0x20000EBC),
        ("addr_watts", 0x20000E0E),
        ("flt_60", 0x42700000),
        ("flt_999", 0x4479C001),
        ("dbl_half", 0x3FE00000),
    ):
        labels[name] = pc()
        buf.extend(struct.pack("<I", val))

    for name, s in (
        ("str_dash", "---"),
        ("str_dash54", "///"),  # '/' (0x2F) is the '-' glyph in the 54px font table
        ("str_999", "999"),
        ("str_fmt3d", "%3d"),
        ("str_C", "C"),
        ("str_W", "W"),
    ):
        labels[name] = pc()
        buf.extend(s.encode("ascii") + b"\x00")
        while len(buf) % 4 != 0:
            buf.append(0)

    for off, kind, arg in fixups:
        src = base_addr + off
        if kind == "ldr_lit":
            buf[off : off + 4] = _enc_ldr_lit(arg[0], src, labels[arg[1]])
        elif kind == "adr":
            buf[off : off + 4] = _enc_adr(arg[0], src, labels[arg[1]])
        elif kind == "b16":
            buf[off : off + 2] = _enc_b16(src, labels[arg])
        elif kind == "b_cond":
            buf[off : off + 2] = _enc_b_cond(src, labels[arg[1]], arg[0])

    return bytes(buf)


def patch_firmware(
    input_path: Path,
    output_path: Path,
    minor_ver: int = 29,
    fix_scroll: bool = True,
    declutter_graph: bool = False,
) -> None:
    data = bytearray(input_path.read_bytes())

    if fix_scroll:
        actual = bytes(data[SCROLL_OFF : SCROLL_OFF + len(SCROLL_ORIG)])
        if actual != SCROLL_ORIG:
            raise ValueError(f"Unexpected bytes at scroll offset 0x{SCROLL_OFF:05x}: {actual.hex()}")
        data[SCROLL_OFF : SCROLL_OFF + len(SCROLL_PATCH)] = SCROLL_PATCH

    if declutter_graph:
        if bytes(data[DECLUTTER_BG_OFF : DECLUTTER_BG_OFF + 2]) != DECLUTTER_BG_ORIG:
            raise ValueError("Unexpected bytes at declutter BG offset")
        if bytes(data[DECLUTTER_LBL_OFF : DECLUTTER_LBL_OFF + 2]) != DECLUTTER_LBL_ORIG:
            raise ValueError("Unexpected bytes at declutter label offset")
        if bytes(data[DECLUTTER_HDR_OFF : DECLUTTER_HDR_OFF + 8]) != DECLUTTER_HDR_ORIG:
            raise ValueError("Unexpected bytes at declutter header call offset")

        stub = build_declutter_header_stub()
        stub_off = DECLUTTER_FUNC_ADDR - BASE_ADDR
        if any(b != 0 for b in data[stub_off : stub_off + len(stub)]):
            raise ValueError("Target padding area 0x08040100 is not empty")

        data[stub_off : stub_off + len(stub)] = stub
        data[DECLUTTER_BG_OFF : DECLUTTER_BG_OFF + 2] = _enc_b16(0x08029664, 0x08029684)
        data[DECLUTTER_LBL_OFF : DECLUTTER_LBL_OFF + 2] = _enc_b16(0x08029880, 0x08029BCC)
        data[DECLUTTER_HDR_OFF : DECLUTTER_HDR_OFF + 8] = _enc_bl(0x08029BD2, DECLUTTER_FUNC_ADDR) + bytes.fromhex("00bf00bf")

    if minor_ver != 28:
        actual_ver = bytes(data[APPVER_MINOR_OFF : APPVER_MINOR_OFF + 2])
        if actual_ver != APPVER_ORIG:
            raise ValueError(f"Unexpected bytes at AppVER offset 0x{APPVER_MINOR_OFF:05x}: {actual_ver.hex()}")
        if not (0 <= minor_ver <= 99):
            raise ValueError("minor_ver must be 0..99")
        data[APPVER_MINOR_OFF] = minor_ver

    output_path.write_bytes(data)
    print(f"Wrote {output_path} ({len(data)} bytes)")


def main() -> None:
    parser = argparse.ArgumentParser(description="Patch Geeboon TC22/HC24 v1.28 firmware.")
    parser.add_argument("input", type=Path, help="Path to stock TC24_TC22_1.28_20260509.bin")
    parser.add_argument("output", type=Path, help="Output patched .bin path")
    parser.add_argument("--minor-ver", type=int, default=29, help="AppVER minor number (default: 29 -> 1.29)")
    parser.add_argument("--no-scroll-fix", action="store_true", help="Skip graph scroll direction patch")
    parser.add_argument("--declutter-graph", action="store_true", help="Replace Graph header with large Temp (C) + Power (W)")
    args = parser.parse_args()
    patch_firmware(
        args.input,
        args.output,
        minor_ver=args.minor_ver,
        fix_scroll=not args.no_scroll_fix,
        declutter_graph=args.declutter_graph,
    )


if __name__ == "__main__":
    main()
