#!/usr/bin/env bash
#
# Flash the panel firmware to a locally connected HAT panel (ESP32-S3).
#
# Run on the machine the panel is plugged into (USB-C).
#
# Single machine (default): flashes what tools/build_fw.sh left in build/.
# Two machines (build host + the machine with the panel on USB): set
# PANEL_DEV_HOST (or YAW_DEV_HOST, shared with the driver scripts) and the
# script first fetches the build from the build host over rsync/SSH into
# build/ next to this script.
#
# Usage:
#   tools/flash.sh                  # (fetch,) autodetect port, flash + monitor
#   tools/flash.sh --no-monitor     # flash, skip the serial monitor
#   tools/flash.sh --port /dev/cu.usbmodemXXXX
#
# Configuration (environment variables, set in your shell profile):
#
#   PANEL_DEV_HOST   — SSH alias / user@host of the build host.
#                      Default: $YAW_DEV_HOST. Both unset or empty: single
#                      machine, no rsync.
#   YAW_REPO_ROOT    — Path of this repository on the build host, relative
#                      to $HOME there. Default: YAW. Only used with a build
#                      host.
#   PANEL_REPO_PATH  — Path of this firmware project on the build host,
#                      relative to $HOME there.
#                      Default: $YAW_REPO_ROOT/hat-panel-v1/firmware
#   PANEL_BAUD       — Flash baud rate. Default 460800.

set -euo pipefail

DEV_HOST="${PANEL_DEV_HOST:-${YAW_DEV_HOST:-}}"
REPO_ROOT="${YAW_REPO_ROOT:-YAW}"
REPO_PATH="${PANEL_REPO_PATH:-${REPO_ROOT}/hat-panel-v1/firmware}"
BAUD="${PANEL_BAUD:-460800}"

PORT=""
DO_MONITOR=1

while [[ $# -gt 0 ]]; do
    case "$1" in
        --port) PORT="$2"; shift 2 ;;
        --no-monitor) DO_MONITOR=0; shift ;;
        -h|--help)
            grep '^#' "$0" | sed 's|^# \?||'
            exit 0
            ;;
        *) echo "Unknown argument: $1" >&2; exit 1 ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
LOCAL_BUILD="${PROJECT_DIR}/build"

if [[ -n "${DEV_HOST}" ]]; then
    mkdir -p "${LOCAL_BUILD}"
    echo "==> fetching build artifacts from ${DEV_HOST}:${REPO_PATH}/build/"
    rsync -az --delete \
        --include='*.bin' \
        --include='*.elf' \
        --include='flasher_args.json' \
        --include='partition_table/' \
        --include='partition_table/*.bin' \
        --include='bootloader/' \
        --include='bootloader/*.bin' \
        --include='*/' \
        --exclude='*' \
        "${DEV_HOST}:${REPO_PATH// /\\ }/build/" \
        "${LOCAL_BUILD}/"
else
    echo "==> using local build in ${LOCAL_BUILD}/ (PANEL_DEV_HOST / YAW_DEV_HOST not set)"
fi

# Autodetect USB serial port if not specified.
if [[ -z "${PORT}" ]]; then
    candidates=( /dev/cu.usbmodem* /dev/cu.usbserial-* /dev/cu.SLAB_USBtoUART /dev/ttyUSB* /dev/ttyACM* )
    for c in "${candidates[@]}"; do
        if [[ -e "$c" ]]; then PORT="$c"; break; fi
    done
fi

if [[ -z "${PORT}" || ! -e "${PORT}" ]]; then
    echo "ERROR: no serial port detected. Plug in the device or pass --port <device>" >&2
    echo "Available serial devices:" >&2
    ls /dev/cu.* /dev/ttyACM* /dev/ttyUSB* 2>/dev/null >&2 || echo "  (none)" >&2
    exit 1
fi

echo "==> port    : ${PORT}"
echo "==> baud    : ${BAUD}"

FLASHER_ARGS="${LOCAL_BUILD}/flasher_args.json"
if [[ ! -f "${FLASHER_ARGS}" ]]; then
    echo "ERROR: ${FLASHER_ARGS} missing — run tools/build_fw.sh first (on the build host if one is set)" >&2
    exit 1
fi

python3 - "${FLASHER_ARGS}" "${LOCAL_BUILD}" > /tmp/.panel_flash_args <<'PY'
import json, sys, os, shlex
args_path, build_dir = sys.argv[1], sys.argv[2]
with open(args_path) as f:
    j = json.load(f)
fs = j["flash_settings"]
extra = j.get("extra_esptool_args", {})
print(f"CHIP={shlex.quote(extra.get('chip', ''))}")
print(f"BEFORE={shlex.quote(extra.get('before', 'default_reset'))}")
print(f"AFTER={shlex.quote(extra.get('after', 'hard_reset'))}")
print(f"FLASH_MODE={shlex.quote(fs['flash_mode'])}")
print(f"FLASH_SIZE={shlex.quote(fs['flash_size'])}")
print(f"FLASH_FREQ={shlex.quote(fs['flash_freq'])}")
parts = []
for offset, filename in j["flash_files"].items():
    parts.append(offset)
    parts.append(os.path.join(build_dir, filename))
print("FLASH_FILES=" + shlex.quote(" ".join(parts)))
PY
# shellcheck disable=SC1091
source /tmp/.panel_flash_args

if [[ -z "${CHIP}" ]]; then
    echo "ERROR: chip not found in ${FLASHER_ARGS} (extra_esptool_args.chip)" >&2
    exit 1
fi

echo "==> chip    : ${CHIP}"
echo "==> mode    : ${FLASH_MODE}"
echo "==> size    : ${FLASH_SIZE}"
echo "==> freq    : ${FLASH_FREQ}"
echo "==> flashing"
esptool.py \
    --chip "${CHIP}" \
    --port "${PORT}" \
    --baud "${BAUD}" \
    --before "${BEFORE}" \
    --after "${AFTER}" \
    write_flash -z \
    --flash_mode "${FLASH_MODE}" \
    --flash_freq "${FLASH_FREQ}" \
    --flash_size "${FLASH_SIZE}" \
    ${FLASH_FILES}

echo
echo "==> flash complete"

if [[ "${DO_MONITOR}" -eq 1 ]]; then
    if [[ -x "${SCRIPT_DIR}/monitor.sh" ]]; then
        exec "${SCRIPT_DIR}/monitor.sh" --port "${PORT}"
    else
        echo "==> monitor: no tools/monitor.sh; falling back to picocom"
        echo "==> ^A ^X to exit picocom"
        exec picocom -b 115200 "${PORT}"
    fi
fi
