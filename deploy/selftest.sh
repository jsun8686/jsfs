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
if [ ! -x "${STORE_BIN}" ]; then
    STORE_BIN="${BIN_DIR}/src/control/jsfs_store"
    MKFS_BIN="${BIN_DIR}/tools/jsfs_mkfs"
fi
DEPLOY_DIR="${SCRIPT_DIR}"

if [ ! -x "${STORE_BIN}" ] || [ ! -x "${MKFS_BIN}" ]; then
    echo "selftest: binaries not found" >&2
    exit 77
fi
if [ ! -c /dev/fuse ] && [ ! -w /dev/fuse ]; then
    echo "selftest: /dev/fuse unavailable" >&2
    exit 77
fi

FSDI=$(printf "0x%x" $(( ($(id -u) << 24) ^ $$ ^ $(date +%s) & 0xFFFFFF )))
BASE=/tmp/jsfs_deploy_selftest_$$
MOUNT="${BASE}_m0"
mkdir -p "${MOUNT}"

"${STORE_BIN}" --host 127.0.0.1 --port 0 >/dev/null 2>&1 &
STORE_PID=$!
cleanup() {
    kill "${STORE_PID}" 2>/dev/null || true
    rm -rf "${BASE}"* 2>/dev/null || true
    rm -f /dev/shm/jsfs_pool_"${FSDI}"* /dev/shm/jsfs_loc_"${FSDI}"* 2>/dev/null || true
}
trap cleanup EXIT

i=0
STORE_PORT=""
while [ $i -lt 100 ]; do
    STORE_PORT=$(ss -ltnp 2>/dev/null | grep "pid=${STORE_PID}" | awk '{print $4}' | grep -o '[0-9]*$' | head -1)
    if [ -n "${STORE_PORT}" ]; then
        break
    fi
    i=$((i + 1))
    sleep 0.05
done
if [ -z "${STORE_PORT}" ]; then
    echo "selftest: store port discovery failed" >&2
    exit 1
fi
STORE_ADDR="127.0.0.1:${STORE_PORT}"

"${MKFS_BIN}" --fsid "${FSDI}" --world 4 --dram 536870912 --hbm 268435456 \
    --dir /dev/shm --store "${STORE_ADDR}" >/dev/null

bash "${DEPLOY_DIR}/jsfs-mount.sh" --fsid "${FSDI}" --mount "${MOUNT}" --store "${STORE_ADDR}" \
    --rank 0 --world 4 --data-dir /dev/shm --hbm 268435456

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
