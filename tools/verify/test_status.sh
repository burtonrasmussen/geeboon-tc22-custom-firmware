#!/usr/bin/env bash
# Show whether a test suite is running, the newest test logs, and whether the
# working tree still matches the last full `make verify`.
#
# Use this instead of long blocking waits while a suite runs.
set -u

root="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$root"

mkdir -p build/logs
if command -v flock >/dev/null 2>&1; then
    : > build/.test.lock
    if flock -n build/.test.lock true 2>/dev/null; then
        echo "test lock : idle"
    else
        echo "test lock : BUSY (a suite is running)"
    fi
fi

echo "logs (newest first):"
found=0
while IFS= read -r log; do
    found=1
    printf '  %-22s %8s  %s  %s\n' \
        "$(basename "$log" .log)" \
        "$(stat -c%s "$log")" \
        "$(date -r "$log" +%H:%M:%S)" \
        "$(tail -n 1 "$log" 2>/dev/null | cut -c1-88)"
done < <(ls -1t build/logs/*.log 2>/dev/null | head -12)
[ "$found" -eq 1 ] || echo "  (no logs yet)"

echo
if [ -x .venv/bin/python ]; then
    python_bin=.venv/bin/python
else
    python_bin=python3
fi
"$python_bin" tools/verify/verify_stamp.py --check --brief 2>/dev/null || true
