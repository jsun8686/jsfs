#!/bin/bash

set -e

HOST=${JSFS_STORE_HOST:-127.0.0.1}
PORT=${JSFS_STORE_PORT:-7788}
POOLD_HOST=${JSFS_POOLD_HOST:-127.0.0.1}
POOLD_PORT=${JSFS_POOLD_PORT:-7789}
BIN_DIR=${JSFS_BIN_DIR:-"$(dirname "$0")/../../build"}
STORE_BIN="$BIN_DIR/src/control/jsfs_store"
POOLD_BIN="$BIN_DIR/src/pool/pool_service/jsfs_poold"
MKFS_BIN="$BIN_DIR/tools/jsfs_mkfs"

if [ ! -x "$STORE_BIN" ]; then
    STORE_BIN="$BIN_DIR/bin/jsfs_store"
    POOLD_BIN="$BIN_DIR/bin/jsfs_poold"
    MKFS_BIN="$BIN_DIR/bin/jsfs_mkfs"
fi

if [ ! -x "$STORE_BIN" ] || [ ! -x "$POOLD_BIN" ]; then
    echo "bootstrap: store or poold binary not found in $BIN_DIR" >&2
    exit 1
fi

"$STORE_BIN" --host "$HOST" --port "$PORT" &
STORE_PID=$!

"$POOLD_BIN" --host "$POOLD_HOST" --port "$POOLD_PORT" &
POOLD_PID=$!

cleanup() {
    kill $STORE_PID $POOLD_PID 2>/dev/null || true
    wait $STORE_PID $POOLD_PID 2>/dev/null
}
trap cleanup EXIT INT TERM

wait_service() {
    local host=$1
    local port=$2
    local i=0
    while [ $i -lt 100 ]; do
        if (exec 3<>/dev/tcp/"$host"/"$port") 2>/dev/null; then
            exec 3>&- 3<&-
            return 0
        fi
        i=$((i + 1))
        sleep 0.05
    done
    return 1
}

if ! wait_service "$HOST" "$PORT"; then
    echo "bootstrap: store not reachable at $HOST:$PORT" >&2
    exit 1
fi
echo "bootstrap: store ready at $HOST:$PORT pid=$STORE_PID"

if ! wait_service "$POOLD_HOST" "$POOLD_PORT"; then
    echo "bootstrap: poold not reachable at $POOLD_HOST:$POOLD_PORT" >&2
    exit 1
fi
echo "bootstrap: poold ready at $POOLD_HOST:$POOLD_PORT pid=$POOLD_PID"

if [ -n "$JSFS_FSID" ]; then
    if [ ! -x "$MKFS_BIN" ]; then
        echo "bootstrap: mkfs binary not found: $MKFS_BIN" >&2
        exit 1
    fi
    WORLD=${JSFS_WORLD:-1}
    DRAM=${JSFS_DRAM:-536870912}
    HBM=${JSFS_HBM:-0}
    DATA_DIR=${JSFS_DATA_DIR:-/dev/shm}
    "$MKFS_BIN" --fsid "$JSFS_FSID" --world "$WORLD" --dram "$DRAM" --hbm "$HBM" \
        --dir "$DATA_DIR" --store "$HOST:$PORT" --poold "$POOLD_HOST:$POOLD_PORT"
    echo "bootstrap: pool registered fsid=$JSFS_FSID data_dir=$DATA_DIR"
fi

wait $STORE_PID
