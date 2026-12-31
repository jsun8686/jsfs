#!/bin/bash
set -e

DATA_DIR=${JSFS_DATA_DIR:-/dev/shm}
PID_DIR=${JSFS_PID_DIR:-/tmp}
PURGE=0

jsfs_alive() {
    [ -n "$1" ] && [ -d "/proc/$1" ] && \
    [ "$(awk '{print $3}' "/proc/$1/stat" 2>/dev/null)" != "Z" ]
}

alive_pids() {
    local pattern=$1
    local out=""
    local pid
    for pid in $(pgrep -f "${pattern}" 2>/dev/null || true); do
        if jsfs_alive "${pid}"; then
            out="${out} ${pid}"
        fi
    done
    echo "${out}"
}

show_help() {
    echo "Usage: $0 [--data-dir path] [--purge]"
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --data-dir) DATA_DIR="$2"; shift 2 ;;
        --purge) PURGE=1; shift ;;
        --help) show_help; exit 0 ;;
        *) echo "Unknown argument: $1"; show_help; exit 1 ;;
    esac
done

DAEMON_PIDS=$(alive_pids "jsfs_daemon")
if [ -n "${DAEMON_PIDS}" ]; then
    for PID in ${DAEMON_PIDS}; do
        kill "${PID}" 2>/dev/null || true
    done
    i=0
    while [ $i -lt 100 ] && [ -n "$(alive_pids jsfs_daemon)" ]; do
        i=$((i + 1))
        sleep 0.1
    done
    pkill -9 -f "jsfs_daemon" 2>/dev/null || true
    echo "teardown: daemons stopped"
else
    echo "teardown: no daemons running"
fi

rm -f "${PID_DIR}"/jsfs_daemon_*.pid 2>/dev/null || true

STORE_PID=$(alive_pids "jsfs_store" | awk '{print $1}')
if [ -n "${STORE_PID}" ]; then
    kill "${STORE_PID}" 2>/dev/null || true
    i=0
    while [ $i -lt 100 ] && jsfs_alive "${STORE_PID}"; do
        i=$((i + 1))
        sleep 0.1
    done
    if jsfs_alive "${STORE_PID}"; then
        kill -9 "${STORE_PID}" 2>/dev/null || true
    fi
    echo "teardown: store stopped"
else
    echo "teardown: store not running"
fi

POOLD_PID=$(alive_pids "jsfs_poold" | awk '{print $1}')
if [ -n "${POOLD_PID}" ]; then
    kill "${POOLD_PID}" 2>/dev/null || true
    i=0
    while [ $i -lt 100 ] && jsfs_alive "${POOLD_PID}"; do
        i=$((i + 1))
        sleep 0.1
    done
    if jsfs_alive "${POOLD_PID}"; then
        kill -9 "${POOLD_PID}" 2>/dev/null || true
    fi
    echo "teardown: poold stopped"
else
    echo "teardown: poold not running"
fi

if [ "${PURGE}" -eq 1 ]; then
    rm -f "${DATA_DIR}"/jsfs_pool_* "${DATA_DIR}"/jsfs_loc_* "${DATA_DIR}"/jsfs_shm_* 2>/dev/null || true
    echo "teardown: pool files purged"
fi
