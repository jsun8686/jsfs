#!/bin/bash
set -e

PROJECT_DIR=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR="${JSFS_BUILD_DIR:-${PROJECT_DIR}/build}"

cmake -S "${PROJECT_DIR}" -B "${BUILD_DIR}" >/dev/null
cmake --build "${BUILD_DIR}" -j >/dev/null
cmake --install "${BUILD_DIR}" >/dev/null

if command -v python3 >/dev/null 2>&1 && python3 -c "import pybind11" >/dev/null 2>&1; then
    rm -rf "${PROJECT_DIR}/python/dist"
    (cd "${PROJECT_DIR}/python" && JSFS_BUILD="${BUILD_DIR}" python3 -m pip wheel . -w dist --no-build-isolation >/dev/null)
else
    echo "build_and_pack: pybind11 unavailable, package without wheel"
fi

bash "${PROJECT_DIR}/script/run_pkg_maker/make_run.sh"
