# TC22 custom firmware `v1.31` — implementation record

Status: **implemented, emulator-verified, and flashed on 2026-11-14; hardware
bench confirmation pending.** Branch `feat/v131`, based on the frozen `v1.28`
reconstruction tag (`935d45a`). Physical heater/scalding behavior still requires
the authorized bench checklist below.

## Deliberate deltas from stock v1.28

`v1.31` is a custom firmware, not a parity reconstruction. Everything below is
intentional. Every other recovered behavior remains the v1.28 source baseline.

| Area | v1.28 | v1.31 |
| :--- | :--- | :--- |
| App version text | `APP:1.28` / `AppVER:1.28` | `APP:1.31` / `AppVER:1.31` |
| Default `g_sys_cfg[0x10]` | `0x30` (Classic, scald off) | `0xB1` (Graph, shut-wake, scald on) |
| Settings migration marker | none | byte `+0x13` = `0x31` (stock never writes it) |
| First-boot language confirm | always `UI_EnterTheme0()` | `UI_SelectTheme()` (configured theme) |
| Theme 1 header | power bar, 54 px temp, SET/TMP, 3x4 telemetry grid | 80 px Temp `C` + 80 px Power `W`; telemetry grid removed |
| Theme 1 no-tip dashes | `---`/`///` erased and redrawn every frame (v1.30) | drawn once per state; no per-frame blank/dash erase |
| Mode-dependent settings | always listed | hidden when inapplicable: Sleep Power Min (Power Drop only), Shutdown Wake (Stand Sensor only), DTC sub-settings (when enabled), preset temps (when presets enabled) |
| Theme 1 strip chart | drawn right-to-left (`x = 299 - col`) | newest at `x = 299`, scrolls left (`x = 20 + col`) |
| Theme 1 state 3 / faults | silent (`0 W` only, plus stock text for E:01) | right-header amber SCALD LOCK card or red fault card; zero permanent pixels |
| Theme 0 scald/fault text | stock wording | `Scald Protection` / `Dock iron on stand to heat.` |
| Menu labels | stock abbreviations/typos | wording audit (see below), dialog titles widened to 300 px |
| Dialogs | value/choice only | lower white area shows option-specific help (16 px, 7 lines max) |
| `UI_EnterTheme1_Reset` | `cur_theme_idx = 0` (bug) | `cur_theme_idx = 1` |

Out of scope for `v1.31`: USB / AT serial logging (`sys?;`, telemetry), custom
GBN themes, and any change to PID, power limiting, tip detection, tip
calibration math or the heater safety chain.

## Defaults and upgrade migration

`g_sys_cfg[0x10]` bit layout (verified in v1.28):

- bits `3..0`: UI theme (`0` Classic, `1` Graph)
- bit `4`: preserved stock bit (stays `1`)
- bit `5`: shutdown wake mode
- bit `6`: PIN enable
- bit `7`: Scalding Protection enable

`Settings_ResetDefaults()` now writes `0xB1` to `+0x10` and `0x31` to `+0x13`.
Byte `+0x13` was audited: stock v1.28, the scattered SRAM initial image and the
AT serial commands never read or write it. Stock v1.28 stores `0x00` there on a
virgin unit, so it is a safe one-shot migration marker.

`Board_InitFromBkp()` loads a valid `0x0800B800` block (`magic == 0x130`) and
then, only when `+0x13 != 0x31`:

1. sets `+0x10 = (+0x10 & 0xF0) | 0x81` (preserves shut-wake/PIN bits, forces
   Graph + Scalding),
2. writes `+0x13 = 0x31`,
3. calls `Flash_MarkDirty()` so `Task_ControlLoop` persists the block.

Every calibration, PID, DTC, PIN and setpoint byte is preserved. Units already
on `v1.31` (marker present) are not touched. The heater-disabled (dry-run) image
still suppresses all flash writes.

## Verification

`tests/test_v131_ui.py` is the new acceptance suite. It covers:

- `Settings_ResetDefaults()` -> `0xB1` / `0x31`;
- migration of a synthetic v1.28 block with distinctive calibration, preset,
  DTC and max-power fields -> values preserved, defaults applied once, dirty bit
  set, second boot idempotent;
- `APP:1.31` on the boot splash and `AppVER:1.31` in About;
- first-boot language confirmation landing on Theme 1;
- Theme 1 <-> Theme 0 cycling and the `UI_EnterTheme1_Reset` index;
- decluttered Theme 1 header (no `0x630C` telemetry bands), newest graph sample
  at `x = 299`, one-sample shift to `x = 298` on the next tick;
- no-tip `---` / `///` block (and `C`) is cached and not repainted on an
  unchanged frame, eliminating the v1.30 dash flicker;
- mode/toggle-dependent rows report the correct visibility (Sleep Power Min,
  Shutdown Wake, Dynamic Boost sub-settings, preset temperatures);
- Scalding Protection card in state 3 with the live tip temperature still
  visible, then a clean erase and power restore after docking;
- non-bit0 fault cards (e.g. `VOLTAGE ERR`) and their clean removal;
- option-specific dialog help, line-width/bounds checks, and no repaint on the
  200 ms idle dialog refresh;
- root/Station wording audit and label widths.

Stock-parity coverage retained on this branch:

- `tests/v131_deltas.py` is the single source of truth for the intentional
  deltas: 34 relocated English menu strings, three inline unit-label bytes
  (`S`→`s`, `Min`→`min`, `℃/w`→`℃/W`), nine `menu_item_t.vis` callbacks
  installed where stock has NULL, and the two settings bytes.
  `tests/test_data_relocations.py` / `test_reset_images.py` fail if that table
  goes stale, so a future wording change cannot silently weaken the audit.
- `tests/test_differential.py` passes in full, except that the two documented
  settings deltas (`+0x10`, `+0x13`) are masked explicitly in the
  `Settings_ResetDefaults` and `Comm_HandleFrame("sys+deinit;")` checks.
- `tests/verify_screens_parity.py` still requires pixel identity for every
  screen `v1.31` does not intentionally change (Classic-theme error/sleep/
  shutdown screens, PIN dialogs, Chinese root menu, key handlers that end on
  unchanged screens, etc.). Intentionally changed screens are listed in
  `V131_INTENTIONAL_DELTAS` and must render a non-blank, different frame; their
  semantics are asserted by `test_v131_ui.py`.
- `tests/test_full_system_diff.py` boots Classic/scald-disabled settings for the
  three scenarios that depend on stock Theme 0/backlight/Run behavior (tests 03,
  07 and active closed-loop parity); virgin-default tests assert `0xB1`/`0x31`.
- `tests/verify_build.py` passes: both images are 369,152 bytes, vectors/RAM
  layout intact, style and background partitions byte-identical to stock, and
  `_etext = 0x0803A770 <= 0x08040900` (about 24.9 KB below the asset partition).

Reproduce:

```bash
make audit-deltas                      # list intentional deltas and affected tests
make verify-fast                       # build + non-UI suites + v131 acceptance
make verify                            # full matrix; writes build/verify.stamp
make verify-check                      # images/firmware vs. the last full verify
make status                            # lock + newest logs + stamp, while a suite runs
```

See `docs/VERIFICATION_WORKFLOW.md` for the test-log, serialization and
skip-list rules used on this branch.

## Flash record (2026-11-14)

User-authorized write of the heater-enabled image:

| Field | Value |
| :--- | :--- |
| Time | 2026-11-14 17:35 MST |
| Image | `build/tc22_fw.bin` |
| Size | 369,152 bytes |
| SHA-256 | `7d5389f94b91edd5b8f36138a58e95006e4708f8f85b752f7841b37207c9e07d` |
| Target | `/dev/sdb`, 512 KiB, `GEEBOON-MSD` / `Upgrade Tool`, USB `0484:5722` |
| Method | `sudo` + Zenity askpass, `MTOOLS_SKIP_CHECK=1 mcopy -o -i /dev/sdb ... ::TC22_131.BIN` |
| Result | `MCOPY_OK`; the bootloader disconnected immediately afterwards (post-write `mdir` could not reopen it) |

The station must still be visually confirmed: `UPDATA SUCCESS! PLEASE UNPLUG
USB.`, then unplug USB-C and boot to `APP:1.31` with the Graph theme. The
heater-enabled image is installed; Scalding Protection is on by default and
blocks heating until the iron is docked once.

## Limits and open items

- The 2026-11-14 flash is not yet bench-confirmed: no visual check of the
  boot screen, Graph header, scalding release, strip-chart direction or menu
  wording has been recorded. Emulator results do not prove real-time
  scheduling, LCD legibility, or the state-3 release path on hardware.
- The right-header card text (`SCALD LOCK`, docking instructions) and the
  English wording are proposals verified only for font fit and pixel bounds.
  Chinese strings use the existing GBK strings.
- `v1.31` keeps the v1.28 `T12`/`C210`/`C115`/`C470`, AT-serial and
  thermometer-calibration caveats recorded in `docs/V128_RECONSTRUCTION.md`.
- `UI_Theme1Draw` caches the left temperature block and power digits; only
  changed states/values are redrawn.
- PID Control Zone is intentionally left in place even though `g_pid.band_mode`
  (PID +0x09) is never set by stock v1.28, so the clamp is inert. When PID
  auto-tuning is added in a future version, expose an explicit enable toggle and
  drive `band_mode` + `pid_band` from the tuner. See the note in
  `UI_DialogGetDesc` (`src/ui_menu.c`).

## Hardware bench checklist (requires explicit authorization)

1. Flash `build/tc22_fw_dryrun.bin` first if desired, then `build/tc22_fw.bin`
   with `./tools/flash_tc22.sh`. Do not energize a heater autonomously.
2. Boot without a tip: `APP:1.31`, Graph theme, `---` / `///` `C`, `0 W`.
3. Insert a T245 tip outside the stand: heater must stay at `0 W`, amber SCALD
   LOCK card visible; dock on the stand: card clears, heating starts.
4. Confirm the waveform adds newest samples at the right edge and scrolls left.
5. Open Station/Tools/DTC: verify spelling, Classic/Graph toggle, and the help
   text in the lower dialog area; toggle Scalding Protection and confirm the
   help changes.
6. Reboot after changing settings to confirm the flash round-trip, then factory
   reset once to confirm the new defaults.
