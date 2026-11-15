# Verification workflow

Rules learned from the v1.31 work. They exist to keep wall-clock time bounded on
this repo's expensive Unicorn suites. Follow them for any change that touches a
shared default, the displayed version, user-visible wording, or a screen the
parity suite compares against stock v1.28.

## Is `make verify` overkill?

Yes for routine iteration; no as a release/flash gate. The full matrix takes
about 25–30 minutes and is dominated by screen parity (~15 min) and full-system
(~8.5 min). Once the code is known-good, use `make verify-fast` per change and
`make test-one` for the affected file. Run the full matrix only when:

- the change touches startup, the linker script, SRAM layout, `.data`/`.bss`, or
  libc/printf;
- a shared default, the settings layout, or flash persistence changes;
- UI drawing or wording changes that the parity suite compares (or you changed a
  screen delta entry);
- you are about to flash hardware or tag a release.

`make verify` records `build/verify.stamp` when it passes. `make verify-check`
compares the current tree and images against that stamp, so you do not need to
rerun the matrix just to answer "is this still the verified build?".

## 0. Announce the run before starting it

Before starting verification, post **short vs long**, the **ETA**, the **reason**,
and how to check progress (`make status`):

| Mode | Command | Typical time | Use when |
|---|---|---|---|
| **Short** | `make verify-fast` (build, verify_build, reset/relocation, differential, e2e, v131 UI) + `make test-one T=...` for affected files | **3–5 min** | UI, wording, docs, test-only, tooling |
| **Long** | `make verify` | **25–30 min** (`full_system` ~8.5 min + `screens_parity` ~15 min) | before flashing/tagging; startup, linker, SRAM, settings/migration, flash persistence, shared control/UI drawing, libc/printf, parser |

Do not start a long run silently; say what is running and when to come back.

## 1. Loop with `make verify-fast`, finish with `make verify`

```bash
make verify-fast      # short: build + verify_build + reset/relocation + differential + e2e + v131 UI (~3-5 min)
make verify           # long: full matrix; writes build/verify.stamp on success
make verify-check     # images/firmware inputs vs. the last full verify
make status           # lock + newest log + last line, while a suite runs
```

Do not run `make verify` as a baseline before the code is ready; it is the final
gate. Run the affected file directly while iterating:

```bash
make test-one T=tests/test_v131_ui.py
make test-one T=tests/test_reset_images.py
```

**Freeze the source before the final matrix.** A cosmetic edit after a passing
run invalidates the stamp and, if you let it, costs another full run. Batch all
edits first; if one lands afterwards, run only the targeted suites unless it
touched layout, settings or shared drawing. The stamp check distinguishes:

- `images` / `firmware_inputs` changed → rerun `make verify` before flashing;
- `build_config` (Makefile) changed → check build rules, rebuild and verify if
  flags moved;
- `reference` / `test_tooling` changed → rerun the affected tests; the image is
  unaffected.

## 2. Logs live in `build/logs/`, never `/tmp`

`tools/run_logged.sh` writes full output to `build/logs/<name>.log` and prints a
`RUN` line plus a one-line `PASS` (or a tail on failure). The Makefile targets use
it. Sandboxed shells get an isolated `/tmp`, so logs written there cannot be
inspected afterwards; `build/` is workspace visible and git-ignored.

## 3. One emulator suite at a time; poll instead of blocking

`tools/run_logged.sh` takes an exclusive `flock` on `build/.test.lock` for the
duration of the command. Two Unicorn suites therefore serialize instead of
fighting for CPU (concurrent runs stretched a 24 s test to 11 min in practice).
The pre-existing `make verify-reconstruction` tests are short and run before the
UI suites; do not launch them in parallel with a UI suite by hand.

While a long suite runs, use `make status` rather than a long blocking wait. It
shows the lock state, each log's age/size/last line, and the verify stamp:

```bash
make status
```

## 4. Audit the blast radius before changing stock-sensitive behavior

```bash
make audit-deltas
```

It reports:

- the intentional deltas recorded in `tests/v131_deltas.py`;
- which `reference/v128-data-relocations.json` string records they affect;
- every test line that encodes a settings offset (`+0x10`, `+0x13`,
  `0x20000440`, `0x0800B800`, `Settings_ResetDefaults`), the stock version
  literals, or a distinctive stock label.

Update the affected assertions **before** running the suite, and keep the
intentional deltas in `tests/v131_deltas.py` as the single source of truth.
`tests/test_data_relocations.py` and `tests/test_reset_images.py` fail if that
table goes stale.

## 5. Validate skip-list candidates one case at a time

When a screen intentionally diverges from stock, add it to
`V131_INTENTIONAL_DELTAS` in `tests/verify_screens_parity.py` **after** checking
that single case:

```bash
python tests/verify_screens_parity.py 25_key_t1_enc_ch3
```

A wrong guess costs a full 36-case run; a targeted check takes seconds. The
harness requires every delta case to be non-blank and actually different from
stock, so a skip-list entry cannot hide a broken render.

## 6. Expect these permanent v1.30/v1.31 deltas in parity tests

- `Settings_ResetDefaults` writes `+0x10 = 0xB1` (Graph + Scalding) and
  `+0x13 = 0x31` (migration marker); see `tests/v131_deltas.py`.
- `Comm_HandleFrame("sys+deinit;")` inherits the same two settings bytes.
- The relocated menu table uses the v1.31 labels (34 strings).
- `verify_build.py` asserts `_etext <= 0x08040900`; the current image ends at
  `0x0803A770`, so adding initialized `.data` bytes is risky (the FLASH image is
  otherwise exactly full up to the background asset at `0x08066200`). Keep new
  state in `.bss` or confirm the link.
