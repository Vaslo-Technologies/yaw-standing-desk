#!/usr/bin/env bash
#
# Serial monitor for the panel - used standalone or after flash.sh finishes.
# Same monitor as the driver (tools/_miniterm.py): quit with Ctrl-].
# Everything is also saved to logs/monitor-<date>-<time>.log next to this
# folder's tools/, so a crash that scrolls away can be sent as a file.
#
# Usage:
#   tools/monitor.sh                # autodetect port, reset, log
#   tools/monitor.sh --port /dev/cu.usbserial-XXXX
#   tools/monitor.sh --no-reset     # attach without resetting the panel
#   tools/monitor.sh --no-log

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PORT=""
BAUD="115200"
RESET_ARG=""
DO_LOG=1

while [[ $# -gt 0 ]]; do
    case "$1" in
        --port) PORT="$2"; shift 2 ;;
        --baud) BAUD="$2"; shift 2 ;;
        --no-reset) RESET_ARG="--no-reset"; shift ;;
        --no-log) DO_LOG=0; shift ;;
        -h|--help) grep '^#' "$0" | sed 's|^# \?||'; exit 0 ;;
        *) echo "Unknown argument: $1" >&2; exit 1 ;;
    esac
done

if [[ -z "${PORT}" ]]; then
    candidates=( /dev/cu.usbserial-* /dev/cu.SLAB_USBtoUART /dev/cu.usbmodem* /dev/ttyUSB* /dev/ttyACM* )
    for c in "${candidates[@]}"; do
        if [[ -e "$c" ]]; then PORT="$c"; break; fi
    done
fi
if [[ -z "${PORT}" || ! -e "${PORT}" ]]; then
    echo "ERROR: no serial port detected. Pass --port <device>" >&2
    exit 1
fi

echo "==> monitoring ${PORT} at ${BAUD} baud"

find_python_with_serial() {
    local candidates=(
        "python3"
        "$HOME/.local/pipx/venvs/pyserial/bin/python"
        "$HOME/.local/pipx/venvs/esptool/bin/python"
    )
    for py in "${candidates[@]}"; do
        if command -v "$py" >/dev/null 2>&1 && "$py" -c "import serial" 2>/dev/null; then
            echo "$py"
            return 0
        fi
    done
    return 1
}

if PYSERIAL_PY=$(find_python_with_serial); then
    ARGS=( "${PORT}" "${BAUD}" )
    [[ -n "${RESET_ARG}" ]] && ARGS+=( "${RESET_ARG}" )
    if [[ "${DO_LOG}" -eq 1 ]]; then
        LOG_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)/logs"
        mkdir -p "${LOG_DIR}"
        ARGS+=( --log "${LOG_DIR}/monitor-$(date +%Y%m%d-%H%M%S).log" )
    fi
    echo "==> exit with Ctrl-]"
    echo
    exec "${PYSERIAL_PY}" "${SCRIPT_DIR}/_miniterm.py" "${ARGS[@]}"
fi

# No pyserial: plain terminals, no log.
echo "==> NOTE: no Python with pyserial (pipx install pyserial) - no log file"
if command -v picocom >/dev/null 2>&1; then
    echo "==> exit with Ctrl-A Ctrl-X (picocom)"
    exec picocom -b "${BAUD}" "${PORT}"
elif command -v screen >/dev/null 2>&1; then
    echo "==> exit with Ctrl-A K Y (screen)"
    exec screen "${PORT}" "${BAUD}"
else
    echo "ERROR: install pyserial (pipx install pyserial) or picocom" >&2
    exit 1
fi
