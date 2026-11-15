# v1.28 reconstruction vs. factory binary — observed differences

Recorded 2026-11-14. Findings are from physical testing by the operator plus
offline disassembly of the immutable reference. **No source or firmware changes
were made during this investigation.**

## Artifacts under comparison

| Artifact | Path / tag | SHA-256 | Size |
|---|---|---|---|
| Factory v1.28 | `firmware/stock/TC24_TC22_1.28_20260509.bin` | `d32587af…6b15` | 369,152 |
| Reconstructed v1.28 | tag `v1.28` @ `935d45a`, built in `/tmp/tc22-v128-wt` | `fc75bf04…2688e5` | 369,152 |

Byte comparison: **68,613 of 369,152 bytes differ (~18.6%)**. Initial SP matches
(`0x20003F08`); reset vector differs (`0x080369D1` reconstructed vs
`0x08037D1D` stock) as expected for relinked code. The v1.28 tag is therefore a
*behavioral* parity claim, not a byte-exact reproduction.

The device currently runs the reconstructed tag build. The v1.31 working tree
(`feat/v131`, HEAD `f8eac69`) was not modified; the tag was built in a detached
worktree with `tools/toolchain` symlinked in.

## Operator observations

1. Factory: sleep temperature cannot be set below **100**.
   Reconstruction: sleep temperature can be set to **0**, and 0 is actually
   stored, even with Min Temp Limit set to 80.
2. Factory: Min Temp Limit floors at **80**.
   Reconstruction: also floors at **80** (unchanged observation).
3. Reconstruction: with Shutdown Delay = 0, the station never powers off; it
   stays in Sleep indefinitely. Unknown whether factory does the same.

## Investigation

### 1. Sleep temperature floor — CONFIRMED DEVIATION

Stock `Dlg_Tools_SleepTempInit` (`0x08035A00`):

```
8035a0e: ldr r1,[r0,#0]        ; r0 = 0x200015D4 -> preset cfg pointer
8035a10: ldrh r2,[r1,#2]       ; preset[1]  = current sleep temp
8035a16: ldrh r1,[r0,#4]       ; sys[2]     -> max_val   (0x20000434)
8035a18: str  r1,[r4,#8]
8035a1a: movs r1,#0
8035a1c: ldrh r2,[r0,#6]       ; sys[3]     -> MIN_VAL   (0x20000436)
8035a1e: str  r2,[r4,#12]
8035a20: ldrh r0,[r0,#8]       ; sys[4]     -> step      (0x20000438)
8035a22: strb r0,[r4,#16]
8035a24: str  r1,[r4,#20]      ; draw_cb = NULL
```

`sys[3]` is `g_sys_cfg_u16[3]`, which is exactly the slot the **Min Temp Limit**
dialog writes (`Dlg_Station_TempLimitOk` writes `g_sys_cfg_u16[2 + param]` with
`param = 1`).

Reconstructed `src/ui_menu.c`:

```c
dlg->max_val = (int32_t)g_sys_cfg_u16[2U];   /* matches stock */
dlg->min_val = 0;                            /* stock reads g_sys_cfg_u16[3] */
dlg->step    = (uint8_t)g_sys_cfg_u16[4U];   /* matches stock */
```

`Settings_ResetDefaults` sets offset `0x06..0x07` to `0x64,0x00` = **100**, the
default Min Temp Limit. This explains the factory observation of a 100 floor:
stock ties the sleep-temp floor to the configured minimum temperature, so the
floor was 100 only because Min Temp Limit was at its 100 default.

This is a genuine reconstruction defect, it is present in the `v1.28` tag itself
(verified with `git show v1.28:src/ui_menu.c`), and it is **not** a v1.31
change — the v1.31 tree still carries `min_val = 0`.

Testable prediction for the factory binary: set Min Temp Limit to 80 first, and
the sleep-temperature floor should become **80**, not 100.

### 2. Min Temp Limit floor of 80 — MATCHES STOCK

Stock `Dlg_Station_TempLimitInit` (`0x080355F4`), for `param = 1`
("Min Temp Limit"):

```
8035612: mov.w r1,#500 ; str r1,[r4,#8]    ; default 500, then overwritten
8035618: movs r1,#80                        ; min_val = 80
803561a: cmp r5,#2 ; bne 0x8035628
8035628: mov.w r2,#480 ; str r2,[r4,#8]     ; max_val = 480
803562e: ldrh r0,[r0,#8]                    ; step = sys[4]
8035630: strb r0,[r4,#16]
8035632: str r1,[r4,#12]                    ; min_val = 80
```

Reconstructed code matches byte-for-byte in behaviour:
`max_val = 480`, `min_val = 80`, `step = g_sys_cfg_u16[4]` for the non-step
cases; `max_val = 30`, `min_val = 1`, `step = 1` for the Temp Step Size case.
No divergence.

### 3. Shutdown Delay = 0 never powers off — MATCHES STOCK

Stock `Tool_StateMachine` sleep/standby tail (`0x0802F49A`):

```
802f4a2: ldr  r0,[r5,#20]        ; settings
802f4a4: ldrb r1,[r0,#6]         ; preset[6] = Shutdown Delay (minutes)
802f4a6: rsb  r2,r1,r1,lsl#4     ; r2 = 15 * minutes
802f4aa: ldr  r1,[r5,#32]        ; standby_timer
802f4ac: lsls r0,r2,#2           ; r0 = 60 * minutes  (limit)
802f4ae: cmp  r1,r0
802f4b0: bcs  0x802f4ba          ; timer >= limit -> evaluate shutdown
802f4b2: adds r1,#1 ; str r1,[r5,#32]   ; else timer++
802f4ba: cmp  r0,#0
802f4bc: ble  0x802f4e2          ; limit == 0 -> RETURN, stay in Sleep
802f4be: beep ; state = 2        ; otherwise power Off
```

So `0` is an explicit "disabled" sentinel in the manufacturer firmware, not an
accident or a reconstruction artifact: at zero the routine returns without ever
advancing to state 2. The reconstruction implements the same guard:

```c
uint32_t limit = (uint32_t)sm->settings->standby_time_m * 60U;
if (sm->standby_timer < limit)      sm->standby_timer++;
else if (limit != 0U) { Buzzer_Beep(50U); Tool_SetState(2U); }
```

The related Run→Sleep guard is also stock-faithful (`sleep_time_s == 0` = never
enter Sleep; stock `0x0802F458..0x0802F46C`). Behaviour is intentional stock
design; the observation is **not** a defect.

## Additional observations

- **Verification-status contradiction.** `reference/v128.json` marks
  `Dlg_Tools_SleepTempInit` (`0x08035A00..0x08035A28`) as
  `reconstructed_and_verified`, yet the reconstruction reads the wrong operand
  (`0` instead of `sys[3]`). The `reconstructed_and_verified` label is therefore
  not trustworthy as evidence for this routine, and by extension the 390-routine
  count should not be read as a parity guarantee.
- **Under-bounded JSON range.** `Tool_StateMachine` is recorded as
  `0x0802F1FE..0x0802F282`, but `0x0802F282` is an interior branch target, not
  the function end. The function's actual final return is `0x0802F4E4`
  (`pop {r4,r5,r6,r7,pc}`), i.e. roughly 0x2E6 bytes larger than recorded. The
  standby logic at `0x0802F49A` lies outside the claimed verified range even
  though it was checked manually here. Whether this is a systematic off-by-one
  in range generation, or specific to this routine, was not determined.
- Both `Dlg_Station_TempLimitInit` symbols appear twice in the routine list
  (`0x080355F4` and `0x08035972`); the second was not examined.

## Status

- No code or firmware changes made, per operator instruction; investigation only.
- Candidate one-line fix for item 1, **not applied**:
  `dlg->min_val = (int32_t)g_sys_cfg_u16[3U];` in `src/ui_menu.c`
  (`Dlg_Tools_SleepTempInit`). Deliberately deferred: active development is on
  v1.31 and deviations from stock in the v1.28 baseline are not planned to be
  fixed recursively.
- Not yet tested on hardware: the Min-Temp-Limit-tracks-sleep-floor prediction
  in item 1, the `sys[3]`-based floor after a settings reset, and whether
  anything else consumes `preset[1] = 0` (e.g. heater setpoint when entering
  Sleep with a zero sleep temperature).

## Reproduction commands

```bash
# Disassemble the stock sleep-temp dialog
tools/toolchain/gcc-arm-none-eabi-9-2019-q4-major/bin/arm-none-eabi-objdump \
  -D -b binary -m arm --disassembler-options=force-thumb \
  --adjust-vma=0x0800C000 --start-address=0x08035A00 --stop-address=0x08035A32 \
  firmware/stock/TC24_TC22_1.28_20260509.bin

# Show the deviation in the tagged source
git show v1.28:src/ui_menu.c | grep -A8 'void Dlg_Tools_SleepTempInit'

# Rebuild the tag without touching the v1.31 tree
git worktree add /tmp/tc22-v128-wt v1.28
ln -sfn "$PWD/tools/toolchain" /tmp/tc22-v128-wt/tools/toolchain
make -C /tmp/tc22-v128-wt build/tc22_fw.bin
```
