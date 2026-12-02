#!/usr/bin/env bash
#
# Build the HAT panel firmware (ESP32-S3).
#
# Usage:
#   tools/build_fw.sh                  # incremental
#   tools/build_fw.sh clean            # idf.py fullclean first
#
# Anchored relative to its own location, so it works from any cwd.

set -euo pipefail

ACTION="${1:-build}"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

IDF_PATH="${IDF_PATH:-${HOME}/esp/esp-idf}"
if [[ ! -f "${IDF_PATH}/export.sh" ]]; then
    echo "ERROR: ESP-IDF not found at ${IDF_PATH}" >&2
    echo "Set IDF_PATH or install at ~/esp/esp-idf" >&2
    exit 1
fi
# shellcheck disable=SC1091
source "${IDF_PATH}/export.sh" >/dev/null

cd "${PROJECT_DIR}"

echo "==> action  : ${ACTION}"
echo "==> idf     : $(idf.py --version 2>&1 | head -1)"
echo "==> project : ${PROJECT_DIR}"
echo

if [[ "${ACTION}" == "clean" ]]; then
    idf.py fullclean
fi

idf.py build

echo
echo "==> build complete"
echo "==> artifacts in ${PROJECT_DIR}/build/"
echo "==> to flash, run on the machine the panel is plugged into:"
echo "    tools/flash.sh"
