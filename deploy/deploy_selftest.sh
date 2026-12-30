#!/bin/bash
set -e

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
BIN_DIR=${JSFS_BIN_DIR:-}
if [ -z "${BIN_DIR}" ]; then
    if [ -x "${SCRIPT_DIR}/../bin/jsfs_store" ]; then
        BIN_DIR="${SCRIPT_DIR}/.."
    else
        BIN_DIR="${SCRIPT_DIR}/../../build"
    fi
fi
STORE_BIN="${BIN_DIR}/bin/jsfs_store"
MKFS_BIN="${BIN_DIR}/bin/jsfs_mkfs"
POOLD_BIN="${BIN_DIR}/bin/jsfs_poold"
DAEMON_BIN="${BIN_DIR}/bin/jsfs_daemon"
if [ ! -x "${STORE_BIN}" ]; then
    STORE_BIN="${BIN_DIR}/src/control/jsfs_store"
    MKFS_BIN="${BIN_DIR}/tools/jsfs_mkfs"
    POOLD_BIN="${BIN_DIR}/src/pool/pool_service/jsfs_poold"
    DAEMON_BIN="${BIN_DIR}/src/daemon/jsfs_daemon"
fi
DEPLOY_DIR="${SCRIPT_DIR}"

if [ ! -x "${STORE_BIN}" ] || [ ! -x "${MKFS_BIN}" ] || [ ! -x "${POOLD_BIN}" ]; then
    echo "selftest: binaries not found" >&2
    exit 77
fi
if [ ! -x "${DAEMON_BIN}" ]; then
    echo "selftest: jsfs_daemon not found, build with libfuse3-dev installed" >&2
    exit 1
fi
if [ ! -c /dev/fuse ] && [ ! -w /dev/fuse ]; then
    echo "selftest: /dev/fuse unavailable" >&2
    exit 77
fi

pick_port() {
    local port=$(( 17800 + RANDOM % 2000 ))
    while (exec 3<>"/dev/tcp/127.0.0.1/${port}") 2>/dev/null; do
        exec 3>&- 3<&-
        port=$(( 17800 + RANDOM % 2000 ))
    done
    echo "${port}"
}

wait_port() {
    local port=$1
    local i=0
    while [ $i -lt 100 ]; do
        if (exec 3<>"/dev/tcp/127.0.0.1/${port}") 2>/dev/null; then
            exec 3>&- 3<&-
            return 0
        fi
        i=$((i + 1))
        sleep 0.05
    done
    return 1
}

FSDI=$(printf "0x%x" $(( ($(id -u) << 24) ^ $$ ^ $(date +%s) & 0xFFFFFF )))
FSDI_HEX=$(printf '%016x' "${FSDI}")
BASE=/tmp/jsfs_deploy_selftest_$$
MOUNT="${BASE}_m0"
mkdir -p "${MOUNT}"

STORE_PORT=$(pick_port)
POOLD_PORT=$(pick_port)
STORE_ADDR="127.0.0.1:${STORE_PORT}"
POOLD_ADDR="127.0.0.1:${POOLD_PORT}"

"${STORE_BIN}" --host 127.0.0.1 --port "${STORE_PORT}" >/dev/null 2>&1 &
STORE_PID=$!
"${POOLD_BIN}" --host 127.0.0.1 --port "${POOLD_PORT}" >/dev/null 2>&1 &
POOLD_PID=$!
cleanup() {
    kill "${STORE_PID}" "${POOLD_PID}" 2>/dev/null || true
    rm -rf "${BASE}"* 2>/dev/null || true
    rm -f /dev/shm/jsfs_shm_"${FSDI_HEX}"* /dev/shm/jsfs_loc_"${FSDI}"* 2>/dev/null || true
}
trap cleanup EXIT

if ! wait_port "${STORE_PORT}"; then
    echo "selftest: store not reachable at ${STORE_ADDR}" >&2
    exit 1
fi
if ! wait_port "${POOLD_PORT}"; then
    echo "selftest: poold not reachable at ${POOLD_ADDR}" >&2
    exit 1
fi

"${MKFS_BIN}" --fsid "${FSDI}" --world 4 --dram 536870912 --hbm 268435456 \
    --dir /dev/shm --store "${STORE_ADDR}" --poold "${POOLD_ADDR}" >/dev/null

bash "${DEPLOY_DIR}/jsfs-mount.sh" --fsid "${FSDI}" --mount "${MOUNT}" --store "${STORE_ADDR}"

TEST_FILE="${MOUNT}/selftest.bin"
DATA="jsfs deploy selftest payload"
echo "${DATA}" >"${TEST_FILE}"
READ_BACK=$(cat "${TEST_FILE}")
if [ "${READ_BACK}" != "${DATA}" ]; then
    echo "selftest: read back mismatch" >&2
    exit 1
fi

STATUS_OUT=$(bash "${DEPLOY_DIR}/jsfs-status.sh" --store "${STORE_ADDR}")
echo "${STATUS_OUT}" | grep -q "fsid=${FSDI}"
if [ $? -ne 0 ]; then
    echo "selftest: status output missing fsid=${FSDI}" >&2
    exit 1
fi
echo "${STATUS_OUT}" | grep -q "pool: fsid="
if [ $? -ne 0 ]; then
    echo "selftest: status output missing pool entry" >&2
    exit 1
fi

bash "${DEPLOY_DIR}/jsfs-umount.sh" --fsid "${FSDI}"

if mount | grep -q " ${MOUNT} "; then
    echo "selftest: mount still present after umount" >&2
    exit 1
fi

bash "${DEPLOY_DIR}/cluster/teardown.sh" --purge

echo "selftest: PASS"
exit 0
