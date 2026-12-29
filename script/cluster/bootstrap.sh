#!/bin/bash

set -e

HOST=${JSFS_STORE_HOST:-127.0.0.1}
PORT=${JSFS_STORE_PORT:-7788}
BIN_DIR=${JSFS_BIN_DIR:-"$(dirname "$0")/../../build"}
STORE_BIN="$BIN_DIR/src/control/jsfs_store"
MKFS_BIN="$BIN_DIR/tools/jsfs_mkfs"

if [ ! -x "$STORE_BIN" ]; then
    echo "bootstrap: store binary not found: $STORE_BIN" >&2
    exit 1
fi

"$STORE_BIN" --host "$HOST" --port "$PORT" &
STORE_PID=$!
trap 'kill $STORE_PID 2>/dev/null; wait $STORE_PID 2>/dev/null' EXIT INT TERM

i=0
while [ $i -lt 100 ]; do
    if (exec 3<>/dev/tcp/"$HOST"/"$PORT") 2>/dev/null; then
        exec 3>&- 3<&-
        break
    fi
    i=$((i + 1))
    sleep 0.05
done

if [ $i -ge 100 ]; then
    echo "bootstrap: store not reachable at $HOST:$PORT" >&2
    exit 1
fi

echo "bootstrap: store ready at $HOST:$PORT pid=$STORE_PID"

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
        --dir "$DATA_DIR" --store "$HOST:$PORT"
    echo "bootstrap: pool registered fsid=$JSFS_FSID data_dir=$DATA_DIR"
fi

wait $STORE_PID
