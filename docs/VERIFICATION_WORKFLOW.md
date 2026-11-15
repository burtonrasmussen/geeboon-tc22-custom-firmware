# Verification workflow

Rules learned from the v1.31 work. They exist to keep wall-clock time bounded on
this repo's expensive Unicorn suites. Follow them for any change that touches a
shared default, the displayed version, user-visible wording, or a screen the
parity suite compares against stock v1.28.

## 1. Loop with `make verify-fast`, finish with `make verify`

```bash
make verify-fast      # build + verify_build + differential + e2e + v131 UI (~2-4 min)
make verify           # full matrix incl. reset/relocation audits, full-system, screen parity
```

Do not run `make verify` as a baseline before the code is ready; it is the final
gate. Run the affected file directly while iterating:

```bash
make test-one T=tests/test_v131_ui.py
make test-one T=tests/test_reset_images.py
```

## 2. Logs live in `build/logs/`, never `/tmp`

`tools/run_logged.sh` writes full output to `build/logs/<name>.log` and prints a
`RUN` line plus a one-line `PASS` (or a tail on failure). The Makefile targets use
it. Sandboxed shells get an isolated `/tmp`, so logs written there cannot be
inspected afterwards; `build/` is workspace visible and git-ignored.

## 3. One emulator suite at a time

`tools/run_logged.sh` takes an exclusive `flock` on `build/.test.lock` for the
duration of the command. Two Unicorn suites therefore serialize instead of
fighting for CPU (concurrent runs stretched a 24 s test to 11 min in practice).
The pre-existing `make verify-reconstruction` tests are short and run before the
UI suites; do not launch them in parallel with a UI suite by hand.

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
