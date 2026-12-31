#!/bin/bash
set -u

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
BIN_DIR=${JSFS_BIN_DIR:-""}
if [ -z "${BIN_DIR}" ]; then
    if [ -x "${SCRIPT_DIR}/../../build/tools/mf_rank_probe" ]; then
        BIN_DIR="${SCRIPT_DIR}/../../build"
    else
        BIN_DIR="${SCRIPT_DIR}/../../output"
    fi
fi
PROBE_BIN="${BIN_DIR}/tools/mf_rank_probe"
if [ ! -x "${PROBE_BIN}" ]; then
    PROBE_BIN="${BIN_DIR}/bin/mf_rank_probe"
fi
POOLD_BIN="${BIN_DIR}/src/pool/pool_service/jsfs_poold"
if [ ! -x "${POOLD_BIN}" ]; then
    POOLD_BIN="${BIN_DIR}/bin/jsfs_poold"
fi
if [ ! -x "${PROBE_BIN}" ] || [ ! -x "${POOLD_BIN}" ]; then
    echo "run_mf_pool_it: binaries not found" >&2
    exit 77
fi
if [ -z "${JSFS_MF_FATBIN:-}" ] || [ -z "${JSFS_DEVICE_ID:-}" ]; then
    echo "run_mf_pool_it: JSFS_MF_FATBIN and JSFS_DEVICE_ID required" >&2
    exit 77
fi
if [ ! -f "${JSFS_MF_FATBIN}" ]; then
    echo "run_mf_pool_it: JSFS_MF_FATBIN file not found: ${JSFS_MF_FATBIN}" >&2
    exit 77
fi
case "${JSFS_DEVICE_ID}" in
    ''|*[!0-9]*)
        echo "run_mf_pool_it: JSFS_DEVICE_ID must be numeric" >&2
        exit 77
        ;;
esac

FSID=${1:-0x6D66726B}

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

POOLD_PORT=${JSFS_POOLD_PORT:-$(pick_port)}

"${POOLD_BIN}" --host 127.0.0.1 --port "${POOLD_PORT}" >/dev/null 2>&1 &
POOLD_PID=$!
cleanup() {
    kill "${POOLD_PID}" 2>/dev/null || true
}
trap cleanup EXIT

if ! wait_port "${POOLD_PORT}"; then
    echo "run_mf_pool_it: poold not reachable at 127.0.0.1:${POOLD_PORT}" >&2
    exit 1
fi

"${PROBE_BIN}" --fsid "${FSID}" --poold "127.0.0.1:${POOLD_PORT}" --phase create
CREATE_RC=$?
if [ "${CREATE_RC}" -ne 0 ]; then
    echo "run_mf_pool_it: FAIL create_rc=${CREATE_RC}" >&2
    exit 1
fi

"${PROBE_BIN}" --fsid "${FSID}" --rank 1 --peer-rank 0 --poold "127.0.0.1:${POOLD_PORT}" \
    --phase verify &
VERIFY_PID=$!

sleep 1

"${PROBE_BIN}" --fsid "${FSID}" --rank 0 --peer-rank 1 --poold "127.0.0.1:${POOLD_PORT}" \
    --phase submit
SUBMIT_RC=$?

wait "${VERIFY_PID}"
VERIFY_RC=$?

if [ "${SUBMIT_RC}" -ne 0 ] || [ "${VERIFY_RC}" -ne 0 ]; then
    echo "run_mf_pool_it: FAIL submit_rc=${SUBMIT_RC} verify_rc=${VERIFY_RC}" >&2
    exit 1
fi
echo "run_mf_pool_it: PASS"
exit 0
