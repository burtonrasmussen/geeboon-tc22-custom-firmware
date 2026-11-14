#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 1 ]]; then
  echo "Usage: $0 <firmware.bin> [8.3_NAME.BIN]"
  exit 1
fi

BIN_PATH="$1"
TARGET_NAME="${2:-TC22_FW.BIN}"

if [[ ! -f "$BIN_PATH" ]]; then
  echo "Error: file not found: $BIN_PATH" >&2
  exit 1
fi

SIZE=$(stat -c%s "$BIN_PATH")
if (( SIZE > 500000 || SIZE < 65536 )); then
  echo "Error: unexpected firmware size ($SIZE bytes)" >&2
  exit 1
fi

DEV=$(lsblk -pnro NAME,LABEL,MODEL | awk '/GEEBOON-MSD|Upgrade(\\x20| )Tool/ {print $1; exit}')
if [[ -z "$DEV" ]]; then
  echo "Error: GEEBOON-MSD (Upgrade Tool) not found. Plug TC22 into USB-C first." >&2
  exit 1
fi

MOUNTPOINT=$(lsblk -nro MOUNTPOINT "$DEV" | head -n1 || true)
if [[ -n "$MOUNTPOINT" ]]; then
  echo "Unmounting $DEV from $MOUNTPOINT..."
  udisksctl unmount -b "$DEV"
fi

echo "Flashing $BIN_PATH ($SIZE bytes) to $DEV as ::$TARGET_NAME..."
sudo env MTOOLS_SKIP_CHECK=1 mcopy -o -i "$DEV" "$BIN_PATH" "::$TARGET_NAME"
sync
echo "Done. Wait for 'UPDATA SUCCESS! PLEASE UNPLUG USB.' on the TC22 display before unplugging."
