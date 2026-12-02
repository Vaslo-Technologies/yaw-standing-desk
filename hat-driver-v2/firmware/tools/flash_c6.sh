#!/usr/bin/env bash
#
# Stage the Wi-Fi co-processor (ESP32-C6) firmware on the driver board.
#
# Run on the machine the driver (ESP32-P4) is plugged into over USB-C,
# after tools/build_c6.sh ran (on the build host if YAW_DEV_HOST is set,
# see tools/flash.sh). Writes build_c6/c6_fw.bin into
# the `storage` partition of the P4 flash (nothing else is touched) and
# resets the board. At boot the driver firmware compares versions and, if
# the C6 is older, sends the image to the C6 over SDIO, then restarts
# once more. The panel shows "Updating desk controller" meanwhile; the
# boot log shows lines tagged "coproc".
#
# Usage:
#   tools/flash_c6.sh                  # (fetch,) auto-detect port, flash, monitor
#   tools/flash_c6.sh --no-monitor
#   tools/flash_c6.sh --port /dev/cu.usbmodemXXXX
#
# Same environment variables as tools/flash.sh (YAW_DEV_HOST,
# YAW_REPO_ROOT, YAW_REPO_PATH, YAW_BAUD). YAW_DEV_HOST unset = single
# machine: the local build_c6/c6_fw.bin is used, no rsync.

set -euo pipefail

DEV_HOST="${YAW_DEV_HOST:-}"
REPO_ROOT="${YAW_REPO_ROOT:-YAW}"
REPO_PATH="${YAW_REPO_PATH:-${REPO_ROOT}/hat-driver-v2/firmware}"
BAUD="${YAW_BAUD:-460800}"

# storage partition 0x840000 + C6 region 0x600000 (net_internal.hpp,
# coproc::REGION_OFFSET; partitions.csv). Must stay below 16 MB.
C6_ADDR=0xE40000
C6_MAX=$((0x1C0000))

PORT=""
DO_MONITOR=1
while [[ $# -gt 0 ]]; do
    case "$1" in
        --port) PORT="$2"; shift 2 ;;
        --no-monitor) DO_MONITOR=0; shift ;;
        -h|--help) grep '^#' "$0" | sed 's|^# \?||'; exit 0 ;;
        *) echo "Unknown argument: $1" >&2; exit 1 ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
LOCAL_DIR="${PROJECT_DIR}/build_c6"
FW="${LOCAL_DIR}/c6_fw.bin"

if [[ -n "${DEV_HOST}" ]]; then
    mkdir -p "${LOCAL_DIR}"
    echo "==> fetching c6_fw.bin from ${DEV_HOST}:${REPO_PATH}/build_c6/"
    rsync -az "${DEV_HOST}:${REPO_PATH// /\\ }/build_c6/c6_fw.bin" "${LOCAL_DIR}/"
else
    echo "==> using local ${FW} (YAW_DEV_HOST not set)"
    if [[ ! -f "${FW}" ]]; then
        echo "ERROR: ${FW} missing - run tools/build_c6.sh first" >&2
        exit 1
    fi
fi

# Sanity: our header, and it fits the region.
if [[ "$(head -c 8 "${FW}")" != "HATC6FW1" ]]; then
    echo "ERROR: ${FW} is not a staged C6 image (run tools/build_c6.sh)" >&2
    exit 1
fi
SIZE=$(wc -c < "${FW}" | tr -d ' ')
if (( SIZE > C6_MAX )); then
    echo "ERROR: ${FW} is ${SIZE} bytes, region holds ${C6_MAX}" >&2
    exit 1
fi

if [[ -z "${PORT}" ]]; then
    for c in /dev/cu.usbmodem* /dev/cu.usbserial-* /dev/ttyACM* /dev/ttyUSB*; do
        if [[ -e "$c" ]]; then PORT="$c"; break; fi
    done
fi
if [[ -z "${PORT}" || ! -e "${PORT}" ]]; then
    echo "ERROR: no serial port detected. Plug in the driver or pass --port" >&2
    exit 1
fi

echo "==> port    : ${PORT}"
echo "==> image   : ${SIZE} bytes -> ${C6_ADDR}"
esptool.py \
    --chip esp32p4 \
    --port "${PORT}" \
    --baud "${BAUD}" \
    --before default_reset \
    --after hard_reset \
    write_flash -z "${C6_ADDR}" "${FW}"

echo
echo "==> staged. The driver updates the C6 at this boot (watch for 'coproc')."

if [[ "${DO_MONITOR}" -eq 1 ]]; then
    exec "${SCRIPT_DIR}/monitor.sh" --port "${PORT}"
fi
