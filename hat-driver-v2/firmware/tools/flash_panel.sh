#!/usr/bin/env bash
#
# Panel flash via the driver: flash the control panel (ESP32-S3, hat_panel)
# without a cable on the panel and without Wi-Fi.
#
# Run on the machine the driver (ESP32-P4) is plugged into over USB-C.
# Takes hat_panel.bin from the panel firmware build (local, or fetched from
# the build host if YAW_DEV_HOST is set), checks it, wraps it in a small header
# (HATPNFW1) and writes it into the panel staging area of the driver's
# `storage` partition (flash 0x840000; nothing else is touched), then
# resets the board. At boot the driver checks the image again (project,
# size, SHA-256) and relays it to the panel over HAT Bus, exactly like a
# panel OTA: desk motion interlocked, progress on the panel, the panel
# verifies, reboots and confirms. The version policy does not apply (same
# version / downgrade are allowed).
#
# The panel must be connected NOW: the image goes only to the panel that is
# on HAT Bus at the boot right after this script. No panel there (within
# 30 s), or anything else interrupts it -> the driver discards the image; a
# panel plugged in later never gets it. Just re-run the script.
#
# Two-machine setup: run it from the copy of the driver firmware folder on
# the machine with the board; that copy only needs tools/ (rsync it from
# the build host).
#
# Log tags to watch: "panel_usb" (staged image) and "panel_ota" (relay).
#
# Usage:
#   tools/flash_panel.sh                       # (fetch,) flash, monitor
#   tools/flash_panel.sh --no-monitor
#   tools/flash_panel.sh --port /dev/cu.usbmodemXXXX
#   tools/flash_panel.sh --build-dir build_v021  # another panel build dir
#   tools/flash_panel.sh --bin ./pnl.bin       # local file, no rsync
#
# Environment (same as tools/flash.sh, plus):
#   YAW_DEV_HOST    SSH alias or user@host of the build host. Unset or
#                   empty: single machine, the panel build is read from
#                   ../../hat-panel-v1/firmware/ in this checkout.
#   YAW_REPO_ROOT   this repository on the build host, relative to $HOME
#                   there (default: YAW)
#   YAW_PANEL_PATH  panel firmware project on the build host, relative to
#                   $HOME there
#                   (default: $YAW_REPO_ROOT/hat-panel-v1/firmware)
#   YAW_BAUD        flash baud rate (default: 460800)
#
# If a C6 image is staged in the same session (tools/flash_c6.sh), the
# driver updates the C6 first, restarts, and relays the panel image right
# after that restart.

set -euo pipefail

DEV_HOST="${YAW_DEV_HOST:-}"
REPO_ROOT="${YAW_REPO_ROOT:-YAW}"
PANEL_PATH="${YAW_PANEL_PATH:-${REPO_ROOT}/hat-panel-v1/firmware}"
BAUD="${YAW_BAUD:-460800}"

# storage partition 0x840000 + panel staging 0x000000 (partitions.csv,
# hat_net/net_panel_ota.cpp). Header sector + image must end below the C6
# region at 0x600000 (flash 0xE40000).
STAGE_ADDR=0x840000

PORT=""
DO_MONITOR=1
BUILD_DIR="build"
LOCAL_BIN=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --port) PORT="$2"; shift 2 ;;
        --no-monitor) DO_MONITOR=0; shift ;;
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --bin) LOCAL_BIN="$2"; shift 2 ;;
        -h|--help) grep '^#' "$0" | sed 's|^# \?||'; exit 0 ;;
        *) echo "Unknown argument: $1" >&2; exit 1 ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
LOCAL_DIR="${PROJECT_DIR}/build_panel"
mkdir -p "${LOCAL_DIR}"

if [[ -n "${LOCAL_BIN}" ]]; then
    FW="${LOCAL_BIN}"
    [[ -f "${FW}" ]] || { echo "ERROR: ${FW} not found" >&2; exit 1; }
elif [[ -n "${DEV_HOST}" ]]; then
    SRC="${PANEL_PATH}/${BUILD_DIR}/hat_panel.bin"
    echo "==> fetching hat_panel.bin from ${DEV_HOST}:${SRC}"
    rsync -az "${DEV_HOST}:${SRC// /\\ }" "${LOCAL_DIR}/hat_panel.bin"
    FW="${LOCAL_DIR}/hat_panel.bin"
else
    # Single machine: the panel project sits next to the driver in this repo.
    FW="${PROJECT_DIR}/../../hat-panel-v1/firmware/${BUILD_DIR}/hat_panel.bin"
    echo "==> using local ${FW} (YAW_DEV_HOST not set)"
    [[ -f "${FW}" ]] || { echo "ERROR: ${FW} not found - build the panel firmware first" >&2; exit 1; }
fi
STAGED="${LOCAL_DIR}/panel_staged.bin"

# Check the image and build header + image; the version goes to a file
# (no heredoc inside $(...): macOS bash 3.2 mis-parses quotes there).
VERSION_FILE="${LOCAL_DIR}/panel_version.txt"
python3 - "${FW}" "${STAGED}" "${VERSION_FILE}" <<'PY'
import hashlib, struct, sys

src, out, ver_out = sys.argv[1], sys.argv[2], sys.argv[3]
data = open(src, "rb").read()

HEADER_SECTOR = 0x1000
STAGING_MAX   = 0x600000 - HEADER_SECTOR   # net_panel_ota.cpp USB_IMAGE_MAX
PANEL_SLOT    = 0x400000                   # panel partitions.csv ota_0/ota_1
LIMIT         = min(STAGING_MAX, PANEL_SLOT)
ESP32S3_CHIP_ID = 9

def die(msg):
    sys.stderr.write("ERROR: %s\n" % msg)
    sys.exit(1)

if len(data) < 32 + 256:
    die("%s is too short for an ESP-IDF app image" % src)
if data[0] != 0xE9:
    die("%s is not an ESP-IDF app image (magic 0x%02X)" % (src, data[0]))
chip_id = struct.unpack_from("<H", data, 12)[0]
desc_magic, = struct.unpack_from("<I", data, 32)
if desc_magic != 0xABCD5432:
    die("%s has no app descriptor" % src)
version = data[32 + 16:32 + 48].split(b"\0", 1)[0].decode(errors="replace")
project = data[32 + 48:32 + 80].split(b"\0", 1)[0].decode(errors="replace")
if project != "hat_panel":
    die("%s is project '%s', not hat_panel (driver image by mistake?)" % (src, project))
if chip_id != ESP32S3_CHIP_ID:
    die("%s is built for chip id %d, not ESP32-S3" % (src, chip_id))
if len(data) > LIMIT:
    die("%s is %d bytes, at most %d fit (panel app slot / staging area)"
        % (src, len(data), LIMIT))

sha = hashlib.sha256(data).digest()
# HATPNFW1 header, layout documented in hat_net/net_panel_ota.cpp:
# magic[8], size u32, sha256[32], state u32 (0xFFFFFFFF = pending), 16 B 0xFF.
hdr = b"HATPNFW1" + struct.pack("<I", len(data)) + sha + b"\xff" * 4 + b"\xff" * 16
assert len(hdr) == 64
with open(out, "wb") as f:
    f.write(hdr + b"\xff" * (HEADER_SECTOR - len(hdr)) + data)
sys.stderr.write("==> image   : %s, %d bytes, sha256 %s\n" % (project, len(data), sha.hex()))
open(ver_out, "w").write(version + "\n")
PY
VERSION="$(cat "${VERSION_FILE}")"

if [[ -z "${PORT}" ]]; then
    for c in /dev/cu.usbmodem* /dev/cu.usbserial-* /dev/ttyACM* /dev/ttyUSB*; do
        if [[ -e "$c" ]]; then PORT="$c"; break; fi
    done
fi
if [[ -z "${PORT}" || ! -e "${PORT}" ]]; then
    echo "ERROR: no serial port detected. Plug in the driver or pass --port" >&2
    exit 1
fi

echo "==> version : ${VERSION}"
echo "==> port    : ${PORT} (driver, ESP32-P4)"
echo "==> staging : $(wc -c < "${STAGED}" | tr -d ' ') bytes -> ${STAGE_ADDR}"
esptool.py \
    --chip esp32p4 \
    --port "${PORT}" \
    --baud "${BAUD}" \
    --before default_reset \
    --after hard_reset \
    write_flash -z "${STAGE_ADDR}" "${STAGED}"

echo
echo "==> staged. The driver relays panel ${VERSION} to the panel connected now"
echo "    (log tags 'panel_usb', 'panel_ota'). No panel -> the image is discarded."

if [[ "${DO_MONITOR}" -eq 1 ]]; then
    exec "${SCRIPT_DIR}/monitor.sh" --port "${PORT}"
fi
