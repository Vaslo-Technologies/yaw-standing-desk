#!/usr/bin/env bash
#
# Build the YAW HAT Driver firmware (ESP32-P4).
#
# Usage:
#   tools/build.sh                  # incremental build
#   tools/build.sh clean            # idf.py fullclean before build
#
# Run from anywhere — the script anchors itself relative to its own location.

set -euo pipefail

ACTION="${1:-build}"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

# Source ESP-IDF environment
IDF_PATH="${IDF_PATH:-${HOME}/esp/esp-idf}"
if [[ ! -f "${IDF_PATH}/export.sh" ]]; then
    echo "ERROR: ESP-IDF not found at ${IDF_PATH}" >&2
    echo "Install via: cd ~/esp && git clone https://github.com/espressif/esp-idf.git && cd esp-idf && ./install.sh esp32p4" >&2
    exit 1
fi
# shellcheck disable=SC1091
source "${IDF_PATH}/export.sh" >/dev/null

cd "${PROJECT_DIR}"

echo "==> action  : ${ACTION}"
echo "==> idf     : $(idf.py --version 2>&1 | head -1)"
echo

if [[ "${ACTION}" == "clean" ]]; then
    idf.py fullclean
fi

idf.py build

echo
echo "==> build complete"
echo "==> artifacts in ${PROJECT_DIR}/build/"
echo "==> to flash, run on the machine the board is plugged into:"
echo "    tools/flash.sh"
