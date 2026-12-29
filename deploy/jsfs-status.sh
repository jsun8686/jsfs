#!/bin/bash
STORE=${JSFS_STORE:-}
DATA_DIR=${JSFS_DATA_DIR:-/dev/shm}
PID_DIR=${JSFS_PID_DIR:-/tmp}
PURGE=0

show_help() {
    echo "Usage: $0 [--store host:port] [--data-dir path] [--purge]"
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --store) STORE="$2"; shift 2 ;;
        --data-dir) DATA_DIR="$2"; shift 2 ;;
        --purge) PURGE=1; shift ;;
        --help) show_help; exit 0 ;;
        *) echo "Unknown argument: $1"; show_help; exit 1 ;;
    esac
done

if [ -n "${STORE}" ]; then
    STORE_HOST="${STORE%%:*}"
    STORE_PORT="${STORE##*:}"
    if (exec 3<>"/dev/tcp/${STORE_HOST}/${STORE_PORT}") 2>/dev/null; then
        echo "store: ${STORE} reachable (pid=$(pgrep -f "jsfs_store.*--port ${STORE_PORT}" | head -1))"
        exec 3>&- 3<&-
    else
        echo "store: ${STORE} unreachable"
    fi
else
    STORE_PID=$(pgrep -f "jsfs_store" | head -1)
    if [ -n "${STORE_PID}" ]; then
        echo "store: running pid=${STORE_PID}"
    else
        echo "store: not running"
    fi
fi

DAEMON_PIDS=$(pgrep -f "jsfs_daemon" 2>/dev/null || true)
if [ -n "${DAEMON_PIDS}" ]; then
    for PID in ${DAEMON_PIDS}; do
        ARGS=$(tr '\0' ' ' <"/proc/${PID}/cmdline" 2>/dev/null || true)
        FSDI=$(echo "${ARGS}" | grep -o '\-\-fsid [^ ]*' | cut -d' ' -f2)
        MOUNT=$(echo "${ARGS}" | grep -o '\-\-mount [^ ]*' | cut -d' ' -f2)
        echo "daemon: pid=${PID} fsid=${FSDI} mount=${MOUNT}"
    done
else
    echo "daemon: none running"
fi

shopt -s nullglob
POOLS=("${DATA_DIR}"/jsfs_pool_*)
if [ ${#POOLS[@]} -eq 0 ]; then
    echo "pool: none found in ${DATA_DIR}"
else
    for POOL in "${POOLS[@]}"; do
        BASE=$(basename "${POOL}")
        FSDI=$(echo "${BASE}" | sed 's/jsfs_pool_//')
        echo "pool: fsid=0x${FSDI} file=${POOL} size=$(stat -c %s "${POOL}")"
    done
fi

if [ "${PURGE}" -eq 1 ]; then
    for POOL in "${POOLS[@]}"; do
        rm -f "${POOL}"
    done
    for PID in ${DAEMON_PIDS}; do
        kill "${PID}" 2>/dev/null || true
    done
    echo "purge: pools and daemons removed"
fi
