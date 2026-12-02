#!/usr/bin/env bash
#
# Build the Wi-Fi co-processor (ESP32-C6) firmware.
#
# The C6 on the driver module runs ESP-Hosted's "network_adapter"
# firmware. It must match the ESP-Hosted version the P4 is built with,
# so it is built from the very sources this project pins
# (managed_components/espressif__esp_hosted/slave) - run tools/build.sh
# first so they exist.
#
# Output: build_c6/c6_fw.bin = 64-byte header (magic "HATC6FW1", image
# size, SHA-256) + network_adapter.bin. Sources and the build itself live
# in ~/.cache/yaw-c6-build. tools/flash_c6.sh (run on the machine the
# board is plugged into) writes it into the `storage` partition; the
# driver firmware then updates the C6
# over SDIO at the next boot (hat_net/net_coproc.cpp).
#
# Usage:
#   tools/build_c6.sh            # incremental
#   tools/build_c6.sh clean      # fresh copy of the sources + full rebuild

set -euo pipefail

ACTION="${1:-build}"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
HOSTED_DIR="${PROJECT_DIR}/managed_components/espressif__esp_hosted"
OUT_DIR="${PROJECT_DIR}/build_c6"
# ESP-Hosted's slave CMake breaks on paths with spaces (a checkout under
# such a path would fail), so sources and build live in a space-free work
# dir; only the result goes to build_c6/.
WORK_DIR="${YAW_C6_WORK_DIR:-${HOME}/.cache/yaw-c6-build}"
SRC_DIR="${WORK_DIR}/esp_hosted"         # slave/ + common/, as in the component

IDF_PATH="${IDF_PATH:-${HOME}/esp/esp-idf}"
if [[ ! -f "${IDF_PATH}/export.sh" ]]; then
    echo "ERROR: ESP-IDF not found at ${IDF_PATH}" >&2
    exit 1
fi
if [[ ! -d "${HOSTED_DIR}/slave" ]]; then
    echo "ERROR: ${HOSTED_DIR}/slave missing - run tools/build.sh first" >&2
    exit 1
fi
# shellcheck disable=SC1091
source "${IDF_PATH}/export.sh" >/dev/null

if [[ "${WORK_DIR}" == *" "* ]]; then
    echo "ERROR: YAW_C6_WORK_DIR must not contain spaces" >&2
    exit 1
fi
if [[ "${ACTION}" == "clean" ]]; then
    rm -rf "${WORK_DIR}" "${OUT_DIR}"
fi
mkdir -p "${SRC_DIR}" "${OUT_DIR}"

# Never build inside managed_components (the component manager owns it).
# Copy the slave project and the shared sources it includes via ../../common.
rsync -a --delete --exclude build --exclude sdkconfig --exclude managed_components \
    --exclude dependencies.lock "${HOSTED_DIR}/slave/" "${SRC_DIR}/slave/"
rsync -a --delete "${HOSTED_DIR}/common/" "${SRC_DIR}/common/"

HOST_VER="$(sed -n 's/^#define ESP_HOSTED_VERSION_\(MAJOR\|MINOR\|PATCH\)_1 \([0-9]*\)/\2/p' \
    "${HOSTED_DIR}/host/esp_hosted_host_fw_ver.h" | paste -sd. -)"
echo "==> ESP-Hosted host version : ${HOST_VER}"
echo "==> idf                     : $(idf.py --version 2>&1 | head -1)"

cd "${SRC_DIR}/slave"
if [[ ! -f sdkconfig ]]; then
    idf.py set-target esp32c6
fi
idf.py build

BIN="${SRC_DIR}/slave/build/network_adapter.bin"
if [[ ! -f "${BIN}" ]]; then
    echo "ERROR: ${BIN} not produced" >&2
    exit 1
fi

# Wrap: header + image. The driver checks magic, size, SHA-256, that it is
# an ESP32-C6 app, and that its version is the host's major.minor.
python3 - "${BIN}" "${OUT_DIR}/c6_fw.bin" "${HOST_VER}" <<'PY'
import hashlib, struct, sys
src, dst, host_ver = sys.argv[1], sys.argv[2], sys.argv[3]
img = open(src, "rb").read()
if img[0] != 0xE9:
    sys.exit("not an ESP-IDF image (magic)")
chip_id = struct.unpack_from("<H", img, 12)[0]
if chip_id != 13:                      # ESP_CHIP_ID_ESP32C6
    sys.exit(f"image is for chip id {chip_id}, not ESP32-C6 (13)")
desc = img[24 + 8:]                    # image header + first segment header
if struct.unpack_from("<I", desc, 0)[0] != 0xABCD5432:
    sys.exit("no app descriptor")
version = desc[16:48].split(b"\0")[0].decode()
if version.split(".")[:2] != host_ver.split(".")[:2]:
    sys.exit(f"C6 image version {version} does not match host {host_ver}")
hdr = b"HATC6FW1" + struct.pack("<I", len(img)) + hashlib.sha256(img).digest()
hdr += b"\0" * (64 - len(hdr))
open(dst, "wb").write(hdr + img)
print(f"==> C6 image {version}: {len(img)} bytes -> {dst}")
PY

echo
echo "==> done. On the machine the board is plugged into:  tools/flash_c6.sh"
