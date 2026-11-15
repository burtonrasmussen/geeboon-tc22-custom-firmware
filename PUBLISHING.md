# Publishing checklist

The repository is committed and ready. `git push` is the only remaining step, and
it is deliberately left to you.

## 1. What was decided

| Decision | Outcome |
| --- | --- |
| Vendor firmware | **Kept and mirrored.** GEEBOON only ships Drive/Baidu links; the stock v1.28 image, release notes and `GBN_MAKER.exe` stay in the repo. Recorded as Tier 2 in [NOTICE](NOTICE) — no license claimed. |
| License | **MIT** for original work only ([LICENSE](LICENSE)). Scoped explicitly so it does not appear to cover vendor bytes. |
| Extracted asset tables | Kept so the reconstruction links, flagged Tier 4 in `NOTICE` as unresolved vendor data. |
| Patched builds | Kept, flagged Tier 3 as derivative works. |
| Author identity | Left as-is: `Burton Rasmussen <181670657+burtonrasmussen@users.noreply.github.com>` in history. See §4 if you want this changed. |
| Default branch | `main` fast-forwarded to `feat/v131` (11 commits, no rewrite, `5fa97ea` is still an ancestor). |
| Personal paths | `/home/burton/...` and `/media/burton/...` replaced with `$HOME`, `$USER` in two docs. |

## 2. Verify before pushing

```bash
cd "1 - Project Stuff/TC22 Soldering Station"

# Vendor artifacts match the hashes in the README and NOTICE
sha256sum -c firmware/SHA256SUMS

# Nothing sensitive is tracked
git ls-files | grep -E '(^|/)\.env$|\.venv/|tools/toolchain/' || echo "clean"
git grep -nEi 'sk-[a-zA-Z0-9]{16,}|BEGIN (RSA|OPENSSH|PRIVATE)' || echo "no secrets"

# Working tree is clean
git status --short
```

Expected: all five `OK`, `clean`, `no secrets`, empty status.

A `make verify-fast` (~3–5 min) is worth running once before the first push even
though this change is docs-only, so the published tree is known-good:

```bash
make verify-fast
```

## 3. Push

```bash
git remote add origin git@github.com:<your-account>/<repo-name>.git
git push -u origin main feat/v131 --tags
```

Then on GitHub: **Settings → Branches → default branch → `main`**.

Suggested repo metadata:

- **Description:** `Reverse engineering, patch tooling and C reconstruction for the Geeboon TC22 soldering station (v1.28 base). Unofficial; not affiliated with GEEBOON.`
- **Topics:** `soldering-station`, `geeboon`, `tc22`, `reverse-engineering`, `firmware`, `arm`, `stm32`, `ghidra`, `unicorn`
- **Releases:** create one from tag `v1.28` and one from `v1.31`; the tag messages
  already describe the content.
- **Issues:** enable. Expect takedown or bug reports there, and answer both
  promptly — that is the norm that keeps mirrors tolerated.

## 4. Optional: change the commit author email

Every commit currently carries `181670657+burtonrasmussen@users.noreply.github.com`, which will be
public. That is normal for a project published under your own name, so the
default here is to leave it. If you would rather not, do it **before** the first
push (rewriting history after publishing breaks every clone):

```bash
pip install git-filter-repo
git filter-repo --email-callback \
  'return email.replace(b"181670657+burtonrasmussen@users.noreply.github.com", b"<id>+burton@users.noreply.github.com")'
git remote add origin git@github.com:<your-account>/<repo-name>.git   # filter-repo drops remotes
```

## 5. After the first push

- Watch the issue tracker for a GEEBOON objection. If one arrives, take the
  vendor bytes down without argument and keep the tooling — the mirror is a
  courtesy, not a right.
- If GEEBOON ever publishes a stable firmware page, replace the mirrored binaries
  with a link and keep only the hashes. `firmware/README.md` is written so that
  swap is a one-line edit.
- Keep `firmware/SHA256SUMS` in sync whenever a mirrored file changes; it is the
  only thing that makes "this is the factory image" checkable by a stranger.

## 6. Safety, one more time

The README leads with a warning because this firmware drives a mains-powered
heater. Before announcing the repo anywhere, make sure the announcement repeats
it: stock-equivalent behavior is bench-verified on **T245 tips only**. Anyone
flashing this with T12, C210, C115 or C470 is running unverified thermal paths on
their own bench, and a wrong image can cook a cartridge or the station.
