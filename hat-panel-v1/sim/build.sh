#!/usr/bin/env bash
#
# Build the desktop simulator of the HAT Panel UI (macOS or Linux).
#
# The simulator compiles the real UI sources (../ui) against LVGL and a fake
# driver (sim_driver.c). See README.md in this folder.
#
# Usage:
#   sim/build.sh                # build the SDL simulator (window)
#   sim/build.sh run            # build and start it
#   sim/build.sh shots [DIR]    # headless: render the screenshot set as PNG
#                               # into DIR (default: sim/screenshots/)
#   sim/build.sh clean          # remove the build directories
#
# The first run clones LVGL (the version the firmware pins, see
# ../firmware/dependencies.lock) into sim/third_party/lvgl. Set LVGL_DIR to
# use an existing LVGL 9.2.2 checkout instead.
#
# Needs: git, cmake, a C compiler, python3. The SDL simulator also needs
# SDL2 and pkg-config; "shots" does not.

set -euo pipefail

LVGL_TAG="v9.2.2"

ACTION="${1:-build}"
case "${ACTION}" in
    build|run|shots|clean) ;;
    -h|--help) grep '^#' "$0" | sed 's|^# \?||'; exit 0 ;;
    *) echo "Unknown argument: ${ACTION}" >&2; exit 1 ;;
esac

SIM_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LVGL="${LVGL_DIR:-${SIM_DIR}/third_party/lvgl}"

if [[ "${ACTION}" == "clean" ]]; then
    rm -rf "${SIM_DIR}/build" "${SIM_DIR}/headless/build"
    echo "==> build directories removed"
    exit 0
fi

if ! command -v cmake >/dev/null 2>&1; then
    echo "ERROR: cmake not found (macOS: brew install cmake; Linux: apt install cmake)" >&2
    exit 1
fi

if [[ ! -f "${LVGL}/CMakeLists.txt" ]]; then
    if [[ -n "${LVGL_DIR:-}" ]]; then
        echo "ERROR: no LVGL sources in LVGL_DIR=${LVGL_DIR}" >&2
        exit 1
    fi
    echo "==> fetching LVGL ${LVGL_TAG} into sim/third_party/lvgl"
    mkdir -p "${SIM_DIR}/third_party"
    git clone --depth 1 --branch "${LVGL_TAG}" -c advice.detachedHead=false \
        https://github.com/lvgl/lvgl.git "${LVGL}"
fi

if [[ "${ACTION}" == "shots" ]]; then
    OUT="${2:-${SIM_DIR}/screenshots}"
    BUILD="${SIM_DIR}/headless/build"
    cmake -S "${SIM_DIR}/headless" -B "${BUILD}" -G "Unix Makefiles" \
        -DLVGL_DIR="${LVGL}" >/dev/null
    cmake --build "${BUILD}" -j
    mkdir -p "${OUT}"
    OUT="$(cd "${OUT}" && pwd)"
    TMP="$(mktemp -d)"
    trap 'rm -rf "${TMP}"' EXIT
    RC=0
    "${BUILD}/hat_panel_headless" "${TMP}" || RC=$?
    # PPM -> PNG with the Python standard library only.
    python3 - "${TMP}" "${OUT}" <<'PY'
import glob, os, struct, sys, zlib

def chunk(tag, data):
    return (struct.pack(">I", len(data)) + tag + data +
            struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

src, dst = sys.argv[1], sys.argv[2]
n = 0
for p in sorted(glob.glob(os.path.join(src, "*.ppm"))):
    with open(p, "rb") as f:
        magic, size, maxval = f.readline(), f.readline(), f.readline()
        w, h = (int(v) for v in size.split())
        rgb = f.read()
    if magic.strip() != b"P6" or maxval.strip() != b"255" or len(rgb) != w * h * 3:
        sys.exit("unexpected PPM: " + p)
    raw = b"".join(b"\0" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    png = (b"\x89PNG\r\n\x1a\n" +
           chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))
    name = os.path.basename(p)[:-4] + ".png"
    with open(os.path.join(dst, name), "wb") as f:
        f.write(png)
    n += 1
print("==> %d screenshots in %s" % (n, dst))
PY
    if [[ "${RC}" -ne 0 ]]; then
        echo "ERROR: the UI checks of the headless run failed (see FAIL lines above)" >&2
    fi
    exit "${RC}"
fi

if ! command -v pkg-config >/dev/null 2>&1 || ! pkg-config --exists sdl2; then
    echo "ERROR: SDL2 not found via pkg-config." >&2
    echo "  macOS: brew install sdl2 pkg-config" >&2
    echo "  Linux: sudo apt install libsdl2-dev pkg-config" >&2
    exit 1
fi

if [[ -n "${LVGL_DIR:-}" ]]; then
    echo "ERROR: the SDL build uses sim/third_party/lvgl; unset LVGL_DIR" >&2
    exit 1
fi

cmake -S "${SIM_DIR}" -B "${SIM_DIR}/build" -G "Unix Makefiles"
cmake --build "${SIM_DIR}/build" -j

echo
echo "==> built: ${SIM_DIR}/build/hat_panel_sim"

if [[ "${ACTION}" == "run" ]]; then
    exec "${SIM_DIR}/build/hat_panel_sim"
fi
