#!/bin/bash
set -e

FSDI=""
MOUNT=""
STORE=""
RANK=0
WORLD=4
DATA_DIR="/dev/shm"
HBM=268435456
DRAM=536870912
PID_DIR=${JSFS_PID_DIR:-/tmp}

show_help() {
    echo "Usage: $0 --fsid <id> --mount <dir> --store <host:port> [--rank N] [--world N]"
    echo "                 [--data-dir path] [--hbm bytes] [--dram bytes]"
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --fsid) FSDI="$2"; shift 2 ;;
        --mount) MOUNT="$2"; shift 2 ;;
        --store) STORE="$2"; shift 2 ;;
        --rank) RANK="$2"; shift 2 ;;
        --world) WORLD="$2"; shift 2 ;;
        --data-dir) DATA_DIR="$2"; shift 2 ;;
        --hbm) HBM="$2"; shift 2 ;;
        --dram) DRAM="$2"; shift 2 ;;
        --help) show_help; exit 0 ;;
        *) echo "Unknown argument: $1"; show_help; exit 1 ;;
    esac
done

if [ -z "${FSDI}" ] || [ -z "${MOUNT}" ] || [ -z "${STORE}" ]; then
    show_help
    exit 1
fi

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
BIN_DIR=${JSFS_BIN_DIR:-}
if [ -z "${BIN_DIR}" ]; then
    if [ -x "${SCRIPT_DIR}/../bin/jsfs_daemon" ]; then
        BIN_DIR="${SCRIPT_DIR}/.."
    else
        BIN_DIR="${SCRIPT_DIR}/../../build"
    fi
fi
DAEMON_BIN="${BIN_DIR}/bin/jsfs_daemon"
if [ ! -x "${DAEMON_BIN}" ]; then
    DAEMON_BIN="${BIN_DIR}/src/daemon/jsfs_daemon"
fi
if [ ! -x "${DAEMON_BIN}" ]; then
    echo "jsfs-mount: daemon binary not found" >&2
    exit 1
fi

STORE_HOST="${STORE%%:*}"
STORE_PORT="${STORE##*:}"
if ! (exec 3<>"/dev/tcp/${STORE_HOST}/${STORE_PORT}") 2>/dev/null; then
    echo "jsfs-mount: store not reachable at ${STORE}, run script/cluster/bootstrap.sh first" >&2
    exit 1
else
    exec 3>&- 3<&-
fi

mkdir -p "${MOUNT}"

PID_FILE="${PID_DIR}/jsfs_daemon_${FSDI}.pid"
nohup "${DAEMON_BIN}" --mount "${MOUNT}" --fsid "${FSDI}" --rank "${RANK}" \
    --world "${WORLD}" --data-dir "${DATA_DIR}" --hbm "${HBM}" --dram "${DRAM}" \
    --store "${STORE}" >/dev/null 2>&1 &
echo $! >"${PID_FILE}"

i=0
while [ $i -lt 200 ]; do
    if mount | grep -q " ${MOUNT} "; then
        echo "jsfs-mount: fsid=${FSDI} mounted at ${MOUNT} pid=$(cat "${PID_FILE}")"
        exit 0
    fi
    if ! kill -0 "$(cat "${PID_FILE}")" 2>/dev/null; then
        echo "jsfs-mount: daemon exited unexpectedly" >&2
        rm -f "${PID_FILE}"
        exit 1
    fi
    i=$((i + 1))
    sleep 0.1
done

echo "jsfs-mount: mount timeout for ${MOUNT}" >&2
kill "$(cat "${PID_FILE}")" 2>/dev/null || true
rm -f "${PID_FILE}"
exit 1
