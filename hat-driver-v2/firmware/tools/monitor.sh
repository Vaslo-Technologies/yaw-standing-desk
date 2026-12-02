#!/usr/bin/env bash
#
# Open a serial monitor on the connected ESP32-P4 device.
#
# Run this on the machine the board is plugged into (USB-C).
#
# Usage:
#   tools/monitor.sh                          # auto-detect port, 115200 baud
#   tools/monitor.sh --port /dev/cu.xxx       # Linux: /dev/ttyACM0
#   tools/monitor.sh --baud 921600

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

PORT=""
BAUD="115200"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --port) PORT="$2"; shift 2 ;;
        --baud) BAUD="$2"; shift 2 ;;
        -h|--help)
            grep '^#' "$0" | sed 's|^# \?||'
            exit 0
            ;;
        *) echo "Unknown argument: $1" >&2; exit 1 ;;
    esac
done

if [[ -z "${PORT}" ]]; then
    candidates=( /dev/cu.usbmodem* /dev/cu.usbserial-* /dev/cu.SLAB_USBtoUART /dev/ttyACM* /dev/ttyUSB* )
    for c in "${candidates[@]}"; do
        if [[ -e "$c" ]]; then PORT="$c"; break; fi
    done
fi

if [[ -z "${PORT}" || ! -e "${PORT}" ]]; then
    echo "ERROR: no serial port detected. Pass --port <device>" >&2
    exit 1
fi

echo "==> monitoring ${PORT} at ${BAUD} baud"

# Prefer the local _miniterm.py wrapper. ESP32-P4 native USB-Serial-JTAG
# maps host DTR/RTS to EN/IO0 strapping while the chip is in ROM
# bootloader. Opening the port with the default DTR=True, RTS=True
# (what `screen` and even `pyserial-miniterm --dtr 0 --rts 0` do
# transiently) latches the chip into download mode after a flash. The
# wrapper sets both lines low *before* the actual open(), avoiding
# that race entirely.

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
    echo "==> exit with Ctrl-]"
    echo
    exec "$PYSERIAL_PY" "${SCRIPT_DIR}/_miniterm.py" "${PORT}" "${BAUD}"
elif command -v screen >/dev/null 2>&1; then
    echo "==> exit with Ctrl-A then K (screen)"
    echo "==> NOTE: screen asserts DTR/RTS on open; if firmware does not"
    echo "          start, press the EN button on the dev board, or"
    echo "          install pyserial: pipx install pyserial"
    echo
    exec screen "${PORT}" "${BAUD}"
elif command -v minicom >/dev/null 2>&1; then
    echo "==> exit with Ctrl-A then X (minicom)"
    echo
    exec minicom -D "${PORT}" -b "${BAUD}"
else
    echo "ERROR: no Python with pyserial, no screen, no minicom." >&2
    echo "Recommended: pipx install pyserial" >&2
    exit 1
fi
