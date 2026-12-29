#!/bin/bash
script_dir=$(cd -P "$(dirname "$0")" && pwd)
install_dir="${script_dir}"
version1="none"

if [ -f "${script_dir}/version.info" ]; then
    version1=$(awk -F ':' '$1=="Version" {gsub(/^[ \t]+|[ \t\r\n]+$/, "", $2); print $2}' "${script_dir}/version.info")
fi

echo "[INFO] jsfs ${version1} uninstall start"

parent_dir=$(dirname "${install_dir}")
rm -rf "${install_dir}"
rm -f "${parent_dir}/latest" 2>/dev/null
rm -f "${parent_dir}/set_env.sh" 2>/dev/null
if [ -z "$(ls "${parent_dir}")" ]; then
    rm -rf "${parent_dir}"
fi

echo "[INFO] jsfs ${version1} uninstall success"
exit 0
