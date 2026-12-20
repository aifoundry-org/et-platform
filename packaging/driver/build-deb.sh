#!/usr/bin/env bash
#
# Build the ET-SOC1 DKMS Debian package from the driver sources in this
# repository.  This intentionally uses dpkg-deb directly so it can run in a
# minimal Ubuntu packaging job without requiring a Debian source package
# toolchain.

set -Eeuo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd -- "${script_dir}/../.." && pwd)"
driver_source="${repo_root}/et-driver"
output_dir="${repo_root}/dist"
module_name="et-soc1"
package_name="et-soc1-dkms"
module_version=""
maintainer="${MAINTAINER:-ET Platform maintainers <opensource@aifoundry.org>}"
keep_temp=false

usage() {
    cat <<'EOF'
Usage: packaging/driver/build-deb.sh [options]

Build an et-soc1-dkms Debian package from et-driver/.

Options:
  --output-dir DIR       Write the .deb to DIR (default: ./dist)
  --source-dir DIR       Use DIR as the et-driver source directory
  --version VERSION      Override et-driver/VERSION for the DKMS/package version
  --maintainer VALUE     Debian Maintainer field
  --keep-temp            Keep the generated package tree for inspection
  -h, --help             Show this help

The resulting package is named et-soc1-dkms_<version>_all.deb.
EOF
}

die() {
    echo "build-deb.sh: error: $*" >&2
    exit 1
}

while (($#)); do
    case "$1" in
        --output-dir)
            (($# >= 2)) || die "--output-dir requires a value"
            output_dir="$2"
            shift 2
            ;;
        --source-dir)
            (($# >= 2)) || die "--source-dir requires a value"
            driver_source="$2"
            shift 2
            ;;
        --version)
            (($# >= 2)) || die "--version requires a value"
            module_version="$2"
            shift 2
            ;;

        --maintainer)
            (($# >= 2)) || die "--maintainer requires a value"
            maintainer="$2"
            shift 2
            ;;
        --keep-temp)
            keep_temp=true
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            die "unknown option: $1 (use --help for usage)"
            ;;
    esac
done

[[ -d "${driver_source}" ]] || die "driver source directory does not exist: ${driver_source}"
[[ -f "${driver_source}/Makefile" ]] || die "missing ${driver_source}/Makefile"
[[ -f "${driver_source}/VERSION" ]] || die "missing ${driver_source}/VERSION"
command -v dpkg-deb >/dev/null || die "dpkg-deb is required"
command -v dpkg >/dev/null || die "dpkg is required"

if [[ -z "${module_version}" ]]; then
    module_version="$(<"${driver_source}/VERSION")"
fi
module_version="${module_version//$'\n'/}"
[[ -n "${module_version}" ]] || die "driver version is empty"
[[ "${module_version}" != */* ]] || die "driver version must not contain '/'"
package_version="${module_version}"
if ! dpkg --compare-versions "${package_version}" eq "${package_version}"; then
    die "invalid Debian package version: ${package_version}"
fi

mkdir -p "${output_dir}"
output_dir="$(cd -- "${output_dir}" && pwd)"
build_root="$(mktemp -d "${TMPDIR:-/tmp}/et-soc1-dkms.XXXXXX")"
cleanup() {
    if [[ "${keep_temp}" == true ]]; then
        echo "Keeping generated package tree: ${build_root}" >&2
    else
        rm -rf "${build_root}"
    fi
}
trap cleanup EXIT

package_root="${build_root}/${package_name}_${package_version}_all"
dkms_source="${package_root}/usr/src/${module_name}-${module_version}"
mkdir -p "${package_root}/DEBIAN" "${dkms_source}" \
    "${package_root}/lib/udev/rules.d" \
    "${package_root}/usr/share/doc/${package_name}"

# DKMS needs the complete source tree because the Makefile lists the
# translation units explicitly.  Do not copy repository metadata or generated
# kernel build output into the package.
tar \
    --exclude=.git \
    --exclude='*.ko' \
    --exclude='*.o' \
    --exclude='*.cmd' \
    --exclude=Module.symvers \
    --exclude=modules.order \
    -C "${driver_source}" -cf - . |
    tar -C "${dkms_source}" -xf -

# Keep the staged version in sync with the release version.  The Makefile
# embeds this file's value in the module, so leaving the repository's version
# here would make the installed module report a different version.
printf '%s\n' "${module_version}" > "${dkms_source}/VERSION"

# These files belong to the source-tree `make dkms` workflow.  Do not ship
# them in the DKMS source package: the hook writes an unmanaged copy of the
# udev rule from DKMS's working directory, while the rule below is package
# owned.
rm -f "${dkms_source}/dkms-post-install" "${dkms_source}/udev-50-et.rules"

cat > "${dkms_source}/dkms.conf" <<EOF
PACKAGE_NAME="${module_name}"
PACKAGE_VERSION="${module_version}"
BUILT_MODULE_NAME[0]="${module_name}"
DEST_MODULE_LOCATION[0]="/updates/dkms"
AUTOINSTALL="yes"

# Override the driver's uname-based default so DKMS can build for kernels
# other than the one currently running.
MAKE[0]="make KDIR=/lib/modules/\${kernelver}/build"
CLEAN="make KDIR=/lib/modules/\${kernelver}/build clean"
EOF

# The udev rule is package-owned rather than installed by DKMS's POST_INSTALL
# hook.  This makes upgrades/removals deterministic and avoids relying on the
# DKMS working directory as the source of the rule.
install -m 0644 "${driver_source}/udev-50-et.rules" \
    "${package_root}/lib/udev/rules.d/50-et.rules"
install -m 0644 "${repo_root}/LICENSE" \
    "${package_root}/usr/share/doc/${package_name}/copyright"

cat > "${package_root}/DEBIAN/control" <<EOF
Package: ${package_name}
Version: ${package_version}
Section: kernel
Priority: optional
Architecture: all
Maintainer: ${maintainer}
Depends: dkms, udev
Suggests: linux-headers-generic
Homepage: https://github.com/aifoundry-org/et-platform
Description: ET-SOC1 PCIe kernel driver (DKMS source)
 This package installs the ET-SOC1 PCIe driver source for DKMS and
 automatically builds it for supported installed Linux kernels.
 .
 Kernel headers for the target kernel must be installed for DKMS to build
 the module.
EOF

cat > "${package_root}/DEBIAN/postinst" <<EOF
#!/bin/sh
set -u

module_name="${module_name}"
module_version="${module_version}"

warn() {
    echo "et-soc1-dkms: warning: \$*" >&2
}

buildable_kernels=""
for kernel_dir in /lib/modules/*; do
    if [ -f "\${kernel_dir}/build/Makefile" ]; then
        buildable_kernels="\${buildable_kernels} \${kernel_dir##*/}"
    fi
done

if [ "\${1:-}" = configure ] && command -v dkms >/dev/null 2>&1; then
    if ! dkms status -m "\${module_name}" -v "\${module_version}" 2>/dev/null |
        grep -Fq "\${module_name}/\${module_version}"; then
        if ! dkms add -m "\${module_name}" -v "\${module_version}"; then
            if [ -n "\${buildable_kernels}" ]; then
                echo "et-soc1-dkms: error: DKMS could not register the module" >&2
                exit 1
            fi
            warn "DKMS could not register the module; install matching kernel headers and retry"
        fi
    fi
    if [ -n "\${buildable_kernels}" ]; then
        for kernelver in \${buildable_kernels}; do
            if ! dkms autoinstall -k "\${kernelver}" -m "\${module_name}" -v "\${module_version}"; then
                echo "et-soc1-dkms: error: DKMS failed to build the module for \${kernelver}" >&2
                exit 1
            fi
        done
    else
        warn "no kernel headers found; DKMS build deferred until headers are installed"
    fi
fi

if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules || warn "could not reload udev rules"
fi

exit 0
EOF

cat > "${package_root}/DEBIAN/prerm" <<EOF
#!/bin/sh
set -u

if [ "\${1:-}" = remove ] || [ "\${1:-}" = deconfigure ] ||
   [ "\${1:-}" = upgrade ] || [ "\${1:-}" = failed-upgrade ]; then
    if command -v dkms >/dev/null 2>&1; then
        dkms remove -m "${module_name}" -v "${module_version}" --all ||
            echo "et-soc1-dkms: warning: DKMS cleanup failed" >&2
    fi
fi

exit 0
EOF

cat > "${package_root}/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -u

if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules || true
fi

exit 0
EOF

chmod 0755 "${package_root}/DEBIAN/postinst" \
    "${package_root}/DEBIAN/prerm" "${package_root}/DEBIAN/postrm"

deb_path="${output_dir}/${package_name}_${package_version}_all.deb"
rm -f "${deb_path}"
dpkg-deb --build --root-owner-group "${package_root}" "${deb_path}" >/dev/null

echo "Built ${deb_path}"
