# Firmware provenance

These images are **mirrored unmodified** from GEEBOON. They are not ours, they
carry no license from us, and they are not covered by the repository's MIT
license — see [`../NOTICE`](../NOTICE).

## Why they are here

GEEBOON ships firmware only as share links: a Google Drive folder and a Baidu
Pan folder, posted through the AliExpress store page and forum threads. Drive
links are periodically replaced or rate-limited, and Baidu is impractical
outside mainland China. That is how a station ends up with no recoverable
original image at all — which is exactly what makes safe modding impossible.
This directory is a durable copy of the bytes GEEBOON published.

A long-running community archive already collates the same files:
[`pwunkz14/Geeboon-HC24-TC22-TA305-HA310-firmware`](https://github.com/pwunkz14/Geeboon-HC24-TC22-TA305-HA310-firmware).
The copies here were verified byte-identical to that archive on 2026-11-14.

## Contents

| File | Bytes | Notes |
| --- | ---: | --- |
| `stock/TC24_TC22_1.28_20260509.bin` | 369,152 | Official v1.28 application image; the immutable reference for all reconstruction work |
| `stock/HC24_TC22_1.28_20260507_release_notes.txt` | 892 | Official release notes, Chinese + English |
| `patched/fw_1.29_scroll_fix.bin` | 369,152 | v1.28 + graph scroll-direction patch, `AppVER` bumped to 1.29 |
| `patched/fw_1.30_declutter.bin` | 369,152 | v1.28 + decluttered graph header, `AppVER` bumped to 1.30 |

`tools/legacy/GBN_MAKER.exe` is also mirrored vendor material — the official `.bin` →
`.gbn` theme wrapper. It is listed in `SHA256SUMS` for the same reason.

## Verified hashes

```
d32587afc1933f8d40611ce8b76ea0dbeda20cd246104a4bfae17553427e6b15  firmware/stock/TC24_TC22_1.28_20260509.bin
1ea5f660d13d3fc6c5274f060c7d6152610ca0a62827776e28f0ff8060c0743e  firmware/stock/HC24_TC22_1.28_20260507_release_notes.txt
c583c03629a4cade0cd580d817c9ca827b479161a750e91da39bb3258ac6e20a  firmware/patched/fw_1.29_scroll_fix.bin
8367596510893e2dd13b1adc438719f4a3d5c6d11a17632c1e4d0ac70a336fad  firmware/patched/fw_1.30_declutter.bin
7f9834f010d72073c2a25084664a3c1d451a78e2d57a3c93b5162c4fffb5cffd  tools/legacy/GBN_MAKER.exe
```

Verify from the repository root:

```bash
sha256sum -c firmware/SHA256SUMS
```

The stock image hash is the same one pinned in `reference/v128.json`, and the
same one contained in GEEBOON's official `HC24_TC22_1.28 20260509.zip` as
distributed through the store's Drive folder. If you obtain the image yourself
and the hash does not match, you do not have the factory v1.28 image and the
reconstruction targets will not line up.

## If you are patching or rebuilding

Keep an unmodified copy of `stock/TC24_TC22_1.28_20260509.bin` outside the
repository before you flash anything. It is the only route back to factory
behavior, and the device's bootloader cannot restore it for you.
