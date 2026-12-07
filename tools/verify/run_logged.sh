#!/usr/bin/env bash
# Run one verification command with its full output kept in build/logs/ and a
# short tail on the console. Emulator-heavy suites serialize on build/.test.lock
# so two of them never compete for CPU (which used to double wall-clock time).
#
# Usage:
#   tools/run_logged.sh [--name NAME] [--tail N] -- <command...>
#
# Environment:
#   TC22_LOG_DIR    log directory (default: <repo>/build/logs)
#   TC22_TAIL       console tail lines (default: 15)
#   TC22_LOCK_WAIT  seconds to wait for the test lock (default: 3600)
set -uo pipefail

if [ "$#" -eq 0 ]; then
    echo "usage: tools/run_logged.sh [--name NAME] [--tail N] -- <command...>" >&2
    exit 2
fi

name=""
tail_lines="${TC22_TAIL:-15}"
while [ "$#" -gt 0 ]; do
    case "$1" in
        --name) name="${2:-}"; shift 2 ;;
        --tail) tail_lines="${2:-15}"; shift 2 ;;
        --) shift; break ;;
        *) break ;;
    esac
done

if [ "$#" -eq 0 ]; then
    echo "run_logged.sh: missing command" >&2
    exit 2
fi

root="$(cd "$(dirname "$0")/../.." && pwd)"
logdir="${TC22_LOG_DIR:-$root/build/logs}"
mkdir -p "$logdir" || exit 2

if [ -z "$name" ]; then
    name="$(basename "$1")"
    name="${name%.py}"
    name="${name%.sh}"
    name="${name//[^A-Za-z0-9_.-]/_}"
fi
log="$logdir/$name.log"

# Serialize emulator-heavy work. The lock is advisory and only applies to
# commands launched through this helper or the Makefile targets that use it.
if command -v flock >/dev/null 2>&1; then
    lock="$root/build/.test.lock"
    mkdir -p "$(dirname "$lock")"
    exec 9>"$lock"
    if ! flock -w "${TC22_LOCK_WAIT:-3600}" 9; then
        echo "run_logged.sh: timed out waiting for $lock" >&2
        exit 2
    fi
fi

start=$(date +%s)
echo "RUN  ${name}  (log: ${log#"$root"/})"
"$@" >"$log" 2>&1
status=$?
elapsed=$(( $(date +%s) - start ))

if [ "$status" -eq 0 ]; then
    # Success: one line only. Full output stays in build/logs/<name>.log.
    echo "PASS ${name} (${elapsed}s)"
else
    # Failure: show the tail so the error is visible without opening the log.
    echo "FAIL ${name} (exit $status, ${elapsed}s)  log: ${log#"$root"/}" >&2
    tail -n "$tail_lines" "$log" >&2 || true
fi
exit "$status"
