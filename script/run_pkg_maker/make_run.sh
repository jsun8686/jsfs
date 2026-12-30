#!/bin/bash
set -e

PKG_MAKER_DIR=$(cd "$(dirname "$0")" && pwd)
PROJECT_DIR=$(cd "${PKG_MAKER_DIR}/../.." && pwd)
OUTPUT_DIR="${PROJECT_DIR}/output"
PKG_DIR="${PKG_MAKER_DIR}/jsfs_pkg"
VERSION=$(cat "${PROJECT_DIR}/VERSION" | tr -d '[:space:]')

GIT_COMMIT=$(git -C "${PROJECT_DIR}" rev-parse HEAD 2>/dev/null || echo "unknown")

if [ "$(uname -m)" = "x86_64" ]; then
    ARCH="x86_64"
elif [ "$(uname -m)" = "aarch64" ]; then
    ARCH="aarch64"
else
    echo "make_run: unsupported arch $(uname -m)" >&2
    exit 1
fi
OS_NAME=$(uname -s | awk '{print tolower($0)}')
ARCH_OS="${ARCH}-${OS_NAME}"

if [ ! -d "${OUTPUT_DIR}/bin" ]; then
    echo "make_run: install tree missing, run cmake --install first" >&2
    exit 1
fi

rm -rf "${PKG_DIR}"
mkdir -p "${PKG_DIR}/jsfs"
cp -r "${OUTPUT_DIR}/." "${PKG_DIR}/jsfs/"

mkdir -p "${PKG_DIR}/jsfs/wheel"
if ls "${PROJECT_DIR}"/python/dist/*.whl >/dev/null 2>&1; then
    cp "${PROJECT_DIR}"/python/dist/*.whl "${PKG_DIR}/jsfs/wheel/"
else
    echo "make_run: wheel not found in python/dist" >&2
    rm -rf "${PKG_DIR}"
    exit 1
fi

find "${PKG_DIR}/jsfs" -name "*.sh" -exec chmod +x {} \;

mkdir -p "${PKG_DIR}/jsfs/script"
cp "${PKG_MAKER_DIR}/install.sh" "${PKG_DIR}/jsfs/script/"
cp "${PKG_MAKER_DIR}/uninstall.sh" "${PKG_DIR}/jsfs/script/"

touch "${PKG_DIR}/jsfs/version.info"
{
    echo "Version:${VERSION}"
    echo "Platform:${ARCH}"
    echo "Kernel:${OS_NAME}"
    echo "CommitId:${GIT_COMMIT}"
} >>"${PKG_DIR}/jsfs/version.info"

FILE_NAME="jsfs-${VERSION}_${OS_NAME}_${ARCH}"
tar -czf "${FILE_NAME}.tar.gz" -C "${PKG_DIR}" jsfs
cat "${PKG_MAKER_DIR}/run_header.sh" "${FILE_NAME}.tar.gz" >"${FILE_NAME}.run"
chmod +x "${FILE_NAME}.run"
mv "${FILE_NAME}.run" "${OUTPUT_DIR}/"
rm -rf "${PKG_DIR}" "${FILE_NAME}.tar.gz"

echo "make_run: ${OUTPUT_DIR}/${FILE_NAME}.run"
