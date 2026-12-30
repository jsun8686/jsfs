#!/bin/bash
set -e

PKG_MAKER_DIR=$(cd "$(dirname "$0")" && pwd)
PROJECT_DIR=$(cd "${PKG_MAKER_DIR}/../.." && pwd)

if [ ! -d "${PROJECT_DIR}/build" ]; then
    echo "pkg selftest: build directory missing" >&2
    exit 77
fi

bash "${PROJECT_DIR}/script/build_and_pack.sh" >/dev/null

VERSION=$(cat "${PROJECT_DIR}/VERSION" | tr -d '[:space:]')
OS_NAME=$(uname -s | awk '{print tolower($0)}')
ARCH=$(uname -m)
RUN_FILE="${PROJECT_DIR}/output/jsfs-${VERSION}_${OS_NAME}_${ARCH}.run"

if [ ! -f "${RUN_FILE}" ]; then
    echo "pkg selftest: run package not found: ${RUN_FILE}" >&2
    exit 1
fi

INSTALL_ROOT="/tmp/jsfs_pkg_selftest_$$"
rm -rf "${INSTALL_ROOT}"

bash "${RUN_FILE}" --install-path="${INSTALL_ROOT}" --no-check --skip-wheel >/dev/null

if [ ! -x "${INSTALL_ROOT}/jsfs/latest/bin/jsfs_mkfs" ]; then
    echo "pkg selftest: jsfs_mkfs missing after install" >&2
    rm -rf "${INSTALL_ROOT}"
    exit 1
fi
if [ ! -x "${INSTALL_ROOT}/jsfs/latest/bin/jsfs_store" ]; then
    echo "pkg selftest: jsfs_store missing after install" >&2
    rm -rf "${INSTALL_ROOT}"
    exit 1
fi
if [ ! -f "${INSTALL_ROOT}/jsfs/lib64/libjsfs_client.so" ] && [ ! -e "${INSTALL_ROOT}/jsfs/latest/lib64/libjsfs_client.so" ]; then
    echo "pkg selftest: libjsfs_client.so missing after install" >&2
    rm -rf "${INSTALL_ROOT}"
    exit 1
fi
if ! grep -q "JSFS_HOME" "${INSTALL_ROOT}/jsfs/set_env.sh"; then
    echo "pkg selftest: set_env.sh missing JSFS_HOME" >&2
    rm -rf "${INSTALL_ROOT}"
    exit 1
fi
if [ ! -x "${INSTALL_ROOT}/jsfs/latest/deploy/jsfs-mount.sh" ]; then
    echo "pkg selftest: deploy scripts missing after install" >&2
    rm -rf "${INSTALL_ROOT}"
    exit 1
fi
if [ ! -f "${INSTALL_ROOT}/jsfs/latest/docs/user_guide.md" ]; then
    echo "pkg selftest: user guide missing after install" >&2
    rm -rf "${INSTALL_ROOT}"
    exit 1
fi

bash "${INSTALL_ROOT}/jsfs/latest/uninstall.sh" >/dev/null

if [ -d "${INSTALL_ROOT}/jsfs" ]; then
    echo "pkg selftest: install dir still present after uninstall" >&2
    rm -rf "${INSTALL_ROOT}"
    exit 1
fi

rm -rf "${INSTALL_ROOT}"
echo "pkg selftest: PASS"
exit 0
