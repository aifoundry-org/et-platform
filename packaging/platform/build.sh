#!/usr/bin/env bash
# Build a Debian package from an already-installed ET Platform tree.
#
# The source tree is copied to /opt/et in the package. No build is performed
# here; run `cmake --install` (or the project build's install target) first.
set -euo pipefail

package_name=et-platform
version=${1-}
source_dir=${2-/opt/et}
output_dir=${3-.}

usage() {
    cat >&2 <<'USAGE'
Usage: build.sh VERSION [SOURCE_DIR] [OUTPUT_DIR]

Build a Debian package containing an existing ET Platform installation.
SOURCE_DIR defaults to /opt/et and OUTPUT_DIR defaults to the current directory.
The output is OUTPUT_DIR/et-platform_VERSION_ARCH.deb, where ARCH is the native
Debian architecture reported by dpkg.

SOURCE_DATE_EPOCH controls timestamps in the archive and defaults to 0.
The package is built without requiring root.
USAGE
}

fail() {
    echo "build.sh: $*" >&2
    exit 1
}

if [ "$#" -gt 3 ]; then
    usage
    fail "expected VERSION [SOURCE_DIR] [OUTPUT_DIR]"
fi
if [ -z "$version" ] || [ "$version" = -h ] || [ "$version" = --help ]; then
    usage
    [ -n "$version" ] || exit 1
    exit 0
fi
case "$version" in
    */*|*\\*) fail "version must not contain a path separator" ;;
esac
[ -d "$source_dir" ] || fail "source directory does not exist: $source_dir"
command -v dpkg >/dev/null 2>&1 || fail "dpkg is required"
command -v dpkg-deb >/dev/null 2>&1 || fail "dpkg-deb is required"
command -v dpkg-shlibdeps >/dev/null 2>&1 || fail "dpkg-shlibdeps is required"
command -v file >/dev/null 2>&1 || fail "file is required for native ELF detection"

architecture=$(dpkg --print-architecture) || fail "could not determine Debian architecture"
[ -n "$architecture" ] || fail "architecture must not be empty"
case "$architecture" in
    */*|*\\*) fail "architecture must not contain a path separator" ;;
esac

case "${SOURCE_DATE_EPOCH-0}" in
    ''|*[!0-9]*) fail "SOURCE_DATE_EPOCH must be a non-negative integer" ;;
esac
epoch=${SOURCE_DATE_EPOCH-0}

mkdir -p "$output_dir"
output=$output_dir/${package_name}_${version}_${architecture}.deb

work_dir=$(mktemp -d "${TMPDIR:-/tmp}/et-platform-deb.XXXXXX")
cleanup() {
    rm -rf "$work_dir"
}
trap cleanup EXIT HUP INT TERM

stage=$work_dir/root
mkdir -p "$stage/DEBIAN" "$stage/opt" "$work_dir/debian"
# `cp -a source/.` retains symlinks, executable bits, and empty directories.
cp -a "$source_dir"/. "$stage/opt/et/"

# dpkg-shlibdeps needs source-package metadata. It scans only native ELF files;
# the installed tree also contains RISC-V firmware and cross-toolchain binaries.
cat > "$work_dir/debian/control" <<CONTROL
Source: $package_name
Section: devel
Priority: optional
Maintainer: ET Platform maintainers <opensource@aifoundry.org>
Standards-Version: 4.6.0

Package: $package_name
Architecture: $architecture
Description: ET Platform toolchain and runtime
 This package contains the contents of an ET Platform installation under
 /opt/et, including host tools, libraries, headers, and device firmware.
CONTROL

native_elf_signature=x86-64
case "$architecture" in
    amd64) native_elf_signature=x86-64 ;;
    arm64) native_elf_signature='ARM aarch64' ;;
    armhf) native_elf_signature='ARM, EABI5' ;;
    i386) native_elf_signature='80386' ;;
    riscv64) native_elf_signature='RISC-V' ;;
    *) native_elf_signature=ELF ;;
esac

native_files=$work_dir/native-files
: > "$native_files"
find "$stage/opt/et" -type f -print0 |
while IFS= read -r -d '' path; do
    description=$(file -b -- "$path")
    case "$description" in
        *ELF*"$native_elf_signature"*) printf '%s\0' "$path" >> "$native_files" ;;
    esac
done

# Resolve system shared-library dependencies for native programs and shared
# objects. `-l` lets dpkg-shlibdeps see libraries shipped inside /opt/et; they
# are not turned into Depends. RISC-V ELF files were excluded above.
depends=
if [ -s "$native_files" ]; then
    deps_output=$(
        cd "$work_dir"
        xargs -0 -r dpkg-shlibdeps -O --ignore-missing-info \
            -l"$stage/opt/et/lib" -l"$stage/opt/et/lib64" < "$native_files"
    ) || fail "could not determine native ELF shared-library dependencies"
    depends=$(printf '%s\n' "$deps_output" |
        sed -n 's/^shlibs:Depends=//p' |
        tr ',' '\n' |
        sed 's/^ *//;s/ *$//' |
        awk 'NF && !seen[$0]++ { if (out) out = out ", " $0; else out = $0 } END { print out }')
fi

cat > "$stage/DEBIAN/control" <<CONTROL
Package: $package_name
Version: $version
Section: devel
Priority: optional
Architecture: $architecture
Maintainer: ET Platform maintainers <opensource@aifoundry.org>
CONTROL
if [ -n "$depends" ]; then
    printf 'Depends: %s\n' "$depends" >> "$stage/DEBIAN/control"
fi
cat >> "$stage/DEBIAN/control" <<'CONTROL'
Description: ET Platform toolchain and runtime
 This package contains the contents of an ET Platform installation under
 /opt/et, including host tools, libraries, headers, and device firmware.
CONTROL

# dpkg-deb makes deterministic member ordering, while normalized mtimes and
# --root-owner-group remove the remaining host-filesystem variation.
find "$stage" -exec touch -h -d "@$epoch" '{}' +
dpkg-deb --build --root-owner-group --uniform-compression \
    -Zgzip -z9 "$stage" "$output" >/dev/null

echo "$output"
