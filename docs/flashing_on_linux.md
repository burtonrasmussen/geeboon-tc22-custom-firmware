# Flashing Geeboon TC22 Firmware on Linux (`GEEBOON-MSD`)

## Bootloader Entry Procedure
1. Turn **AC mains power OFF** and unplug USB-C (wait ~5 seconds for internal capacitors to discharge).
2. With **AC mains still OFF**, plug USB-C into the front data port. USB bus power wakes the MCU directly into the `GEEBOON-MSD` bootloader (`USB ON` on display).
3. Once in bootloader mode, AC mains can be switched back ON if desired and the device remains in bootloader mode until flashing completes or USB-C is unplugged.

## USB Device Identity
When plugged into a PC via the front USB-C data port, the TC22 enumerates as:
- **USB VID:PID:** `0484:5722` (`Specialix USB MSDBoot Loader`)
- **SCSI Model:** `GEEBOON Upgrade Tool 1.0`
- **Block Geometry:** `256` × `2048-byte` logical blocks (`512 KiB`)
- **Filesystem:** Virtual FAT containing `READY.TXT` (0 bytes)
- **Display:** `USB ON`

---

## Why Standard Linux `cp` and `dd oflag=sync` Fail

1. **`cp` to `/media/burton/GEEBOON-MSD/`:**
   - `udisks2` mounts `vfat` with `-o flush`.
   - When `cp` creates a new file (`O_CREAT`), `vfat` with `-o flush` immediately writes a 0-byte directory entry (and/or LFN entries for long filenames), or flushes clusters out of the order the bootloader expects.
   - **Result:** The TC22 stays on `USB ON`, ignores the transfer, and the file disappears on remount.

2. **`dd ... oflag=sync bs=2048`:**
   - `oflag=sync` forces a FAT directory entry update after every 2 KB write.
   - The bootloader sees the directory entry mid-transfer, stops early (e.g., `BIN 15` = 30 KB instead of 369 KB), and reports `UPDATA SUCCESS! PLEASE UNPLUG USB.` without having flashed the full firmware (leaving the previous app intact).

---

## Verified Flashing Method (`mtools` / `mcopy`)

`mcopy` bypasses the Linux kernel `vfat` driver and writes directly to `/dev/sdX` in the exact sequence simple embedded MSD bootloaders expect: **data clusters first → FAT → 8.3 directory entry last**.

1. Unmount `/dev/sdX` if `udisks2` auto-mounted it (`udisksctl unmount -b /dev/sdb`).
2. Run `mcopy` with `MTOOLS_SKIP_CHECK=1` and a strict 8.3 uppercase filename:
   ```bash
   sudo env MTOOLS_SKIP_CHECK=1 mcopy -o -i /dev/sdb firmware/patched/fw_1.29_scroll_fix.bin ::TC22_129.BIN
   sync
   ```
3. **Expected Result:**
   - The station flashes all blocks (`BIN 181`), displays `UPDATA SUCCESS! PLEASE UNPLUG USB.`, and disconnects from USB.
   - Unplugging USB-C reboots into the new firmware.

> Use `./tools/flash_tc22.sh <firmware.bin> [8.3_NAME.BIN]` to automate device detection, unmounting, and `mcopy`.
