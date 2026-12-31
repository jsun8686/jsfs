#!/bin/bash
set -e

FSDI=""
MOUNT=""
PID_DIR=${JSFS_PID_DIR:-/tmp}

jsfs_alive() {
    [ -n "$1" ] && [ -d "/proc/$1" ] && \
    [ "$(awk '{print $3}' "/proc/$1/stat" 2>/dev/null)" != "Z" ]
}

show_help() {
    echo "Usage: $0 --fsid <id> | --mount <dir>"
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --fsid) FSDI="$2"; shift 2 ;;
        --mount) MOUNT="$2"; shift 2 ;;
        --help) show_help; exit 0 ;;
        *) echo "Unknown argument: $1"; show_help; exit 1 ;;
    esac
done

if [ -z "${FSDI}" ] && [ -z "${MOUNT}" ]; then
    show_help
    exit 1
fi

if [ -z "${FSDI}" ] && [ -n "${MOUNT}" ]; then
    PID=$(pgrep -f "jsfs_daemon.*--mount ${MOUNT}" | head -1)
elif [ -z "${MOUNT}" ] && [ -n "${FSDI}" ]; then
    PID=$(pgrep -f "jsfs_daemon.*--fsid ${FSDI}" | head -1)
else
    PID=$(pgrep -f "jsfs_daemon.*--fsid ${FSDI}.*--mount ${MOUNT}" | head -1)
fi

if [ -n "${FSDI}" ]; then
    PID_FILE="${PID_DIR}/jsfs_daemon_${FSDI}.pid"
    if [ -z "${PID}" ] && [ -f "${PID_FILE}" ]; then
        PID=$(cat "${PID_FILE}")
    fi
else
    PID_FILE=""
fi

if [ -z "${PID}" ]; then
    echo "jsfs-umount: no daemon found"
    rm -f "${PID_FILE}" 2>/dev/null || true
    exit 0
fi

kill "${PID}" 2>/dev/null || true

i=0
while [ $i -lt 100 ]; do
    if ! jsfs_alive "${PID}"; then
        break
    fi
    i=$((i + 1))
    sleep 0.1
done

if jsfs_alive "${PID}"; then
    kill -9 "${PID}" 2>/dev/null || true
fi

rm -f "${PID_FILE}" 2>/dev/null || true
echo "jsfs-umount: daemon pid=${PID} stopped"
