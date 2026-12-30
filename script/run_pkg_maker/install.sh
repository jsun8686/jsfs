#!/bin/bash
install_flag=y
uninstall_flag=n
install_path_flag=n
target_dir=""
script_dir=$(cd "$(dirname "$0")" && pwd)
version1="none"
pkg_arch="none"
os1="none"
default_install_dir="/usr/local/jsfs"

print() {
    echo "[${1}] ${2}"
}

print_help() {
    echo "--install-path=<path>    Install to specific dir"
    echo "--uninstall              Uninstall product"
    echo "--no-check               Skip arch check"
    echo "--skip-wheel             Skip python wheel installation"
}

get_version_in_file() {
    if [ -f "${script_dir}/../version.info" ]; then
        version1=$(awk -F ':' '$1=="Version" {gsub(/^[ \t]+|[ \t\r\n]+$/, "", $2); print $2}' "${script_dir}/../version.info")
        pkg_arch=$(awk -F ':' '$1=="Platform" {gsub(/^[ \t]+|[ \t\r\n]+$/, "", $2); print $2}' "${script_dir}/../version.info")
        os1=$(awk -F ':' '$1=="Kernel" {gsub(/^[ \t]+|[ \t\r\n]+$/, "", $2); print $2}' "${script_dir}/../version.info")
    fi
    print "INFO" "jsfs version: ${version1} arch: ${pkg_arch} os: ${os1}"
}

parse_script_args() {
    while true; do
        case "$1" in
        --install-path=*)
            install_path_flag=y
            target_dir=$(echo "$1" | cut -d"=" -f2-)
            target_dir="${target_dir}/jsfs"
            shift
            ;;
        --uninstall)
            uninstall_flag=y
            shift
            ;;
        --no-check)
            nocheck=y
            shift
            ;;
        --skip-wheel)
            skip_wheel=y
            shift
            ;;
        --help)
            print_help
            exit 0
            ;;
        --*)
            shift
            ;;
        *)
            break
            ;;
        esac
    done
}

check_arch() {
    local local_arch
    if [ "$(uname -m)" = "x86_64" ]; then
        local_arch="x86_64"
    elif [ "$(uname -m)" = "aarch64" ]; then
        local_arch="aarch64"
    else
        print "ERROR" "unsupported arch $(uname -m)"
        exit 1
    fi
    if [ "${local_arch}" != "${pkg_arch}" ]; then
        print "ERROR" "pkg arch ${pkg_arch} != local arch ${local_arch}"
        exit 1
    fi
    local local_os
    local_os=$(uname -s | awk '{print tolower($0)}')
    if [ "${local_os}" != "${os1}" ]; then
        print "ERROR" "pkg os ${os1} != local os ${local_os}"
        exit 1
    fi
}

delete_install_files() {
    if [ -z "$1" ]; then
        return 0
    fi
    if [ -d "$1" ]; then
        rm -rf "$1"
    fi
}

delete_latest() {
    cd "$1/.." || return 0
    rm -rf latest
    rm -f set_env.sh
}

uninstall_process() {
    if [ ! -d "$1" ]; then
        return 0
    fi
    print "INFO" "jsfs $(basename "$1") uninstall start"
    delete_latest "$1"
    delete_install_files "$1"
    local parent_dir
    parent_dir=$(cd "$1/.." && pwd)
    if [ -z "$(ls "${parent_dir}")" ]; then
        rm -rf "${parent_dir}"
    fi
    print "INFO" "jsfs $(basename "$1") uninstall success"
}

install_wheel() {
    if [ "${skip_wheel}" = "y" ]; then
        return 0
    fi
    local wheel_dir="${1}/wheel"
    if [ ! -d "${wheel_dir}" ]; then
        print "INFO" "wheel not packaged, skip"
        return 0
    fi
    local pip_path
    pip_path=$(which pip3 2>/dev/null)
    if [ -z "${pip_path}" ]; then
        print "WARNING" "pip3 not found, skip wheel install"
        return 0
    fi
    local python_version
    python_version=$(python3 -c "import sys; print(''.join(map(str, sys.version_info[:2])))" 2>/dev/null)
    local wheel_package
    wheel_package=$(find "${wheel_dir}" -name "jsfs-*-cp${python_version}*.whl" -print -quit 2>/dev/null)
    if [ -z "${wheel_package}" ]; then
        print "WARNING" "wheel for python ${python_version} not found, skip"
        return 0
    fi
    print "INFO" "install wheel: $(basename "${wheel_package}")"
    pip3 install "${wheel_package}" --force-reinstall >/dev/null 2>&1 || \
        print "WARNING" "wheel install failed, continue"
}

install_to_path() {
    local install_dir="${default_install_dir}/${version1}"
    if [ -d "${install_dir}" ]; then
        uninstall_process "${install_dir}"
    fi
    mkdir -p "${install_dir}"
    cp -r "${script_dir}/../bin" "${install_dir}/"
    cp -r "${script_dir}/../lib64" "${install_dir}/"
    cp -r "${script_dir}/../include" "${install_dir}/"
    cp -r "${script_dir}/../deploy" "${install_dir}/"
    cp -r "${script_dir}/../script" "${install_dir}/"
    if [ -d "${script_dir}/../docs" ]; then
        cp -r "${script_dir}/../docs" "${install_dir}/"
    fi
    if [ -d "${script_dir}/../wheel" ]; then
        cp -r "${script_dir}/../wheel" "${install_dir}/"
    fi
    cp "${script_dir}/../version.info" "${install_dir}/"
    cp "${script_dir}/uninstall.sh" "${install_dir}/"

    cd "${default_install_dir}"
    ln -snf "${version1}" latest

    install_wheel "${install_dir}"
}

generate_set_env() {
    local env_file="${default_install_dir}/set_env.sh"
    cat >"${env_file}" <<EOF
export JSFS_HOME=${default_install_dir}/latest
export LD_LIBRARY_PATH=${default_install_dir}/latest/lib64:\$LD_LIBRARY_PATH
export PATH=${default_install_dir}/latest/bin:\$PATH
EOF
    print "INFO" "env file: ${env_file}"
}

main() {
    parse_script_args "$@"
    get_version_in_file

    if [ "${uninstall_flag}" = "y" ]; then
        uninstall_process "${default_install_dir}/${version1}"
        exit 0
    fi

    if [ -n "${target_dir}" ] && [[ ! "${target_dir}" = /* ]]; then
        print "ERROR" "use absolute path for --install-path"
        exit 1
    fi
    if [ "${install_path_flag}" = "y" ]; then
        default_install_dir="${target_dir}"
    fi

    if [ "${nocheck}" != "y" ]; then
        check_arch
    fi

    print "INFO" "install into ${default_install_dir}"
    install_to_path
    generate_set_env
    print "INFO" "jsfs install success"
}

main "$@"
exit 0
