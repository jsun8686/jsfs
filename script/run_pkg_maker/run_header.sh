#!/bin/bash
SCRIPT_PATH=$(readlink -f "$0") || { echo "readlink failed"; exit 1; }
TMP_DIR=$(dirname "$SCRIPT_PATH")

PAYLOAD_LINE=$(awk '/^__JSFS_PAYLOAD__$/{print NR; exit}' "$SCRIPT_PATH")
if [ -z "${PAYLOAD_LINE}" ]; then
    echo "payload marker not found" >&2
    exit 1
fi

while true; do
    RAND_VAL=$RANDOM
    FILE_NAME="tmp_jsfs_pkg_${RAND_VAL}"
    TARGET_DIR="${TMP_DIR}/${FILE_NAME}"
    ARCHIVE_PATH="${TARGET_DIR}.tar.gz"
    if [ ! -e "${TARGET_DIR}" ] && [ ! -e "${ARCHIVE_PATH}" ]; then
        break
    fi
    sleep 0.1
done

tail -n +$((PAYLOAD_LINE + 1)) "$SCRIPT_PATH" >"${ARCHIVE_PATH}" || exit 1
mkdir -p "${TARGET_DIR}" || { rm -f "${ARCHIVE_PATH}"; exit 1; }
tar -xf "${ARCHIVE_PATH}" -C "${TARGET_DIR}" || { rm -rf "${TARGET_DIR}" "${ARCHIVE_PATH}"; exit 1; }

bash "${TARGET_DIR}/jsfs/script/install.sh" "$@"
EXIT_CODE=$?

rm -rf "${TARGET_DIR}" "${ARCHIVE_PATH}"
exit ${EXIT_CODE}

__JSFS_PAYLOAD__
