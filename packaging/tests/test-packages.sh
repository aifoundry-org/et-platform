#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
version=0.42.91234
mkdir -p "$tmp/et/bin" "$tmp/dist"
cp /bin/true "$tmp/et/bin/test-program"
ln -s test-program "$tmp/et/bin/test-link"
"$root/packaging/platform/build.sh" "$version" "$tmp/et" "$tmp/dist"
"$root/packaging/driver/build.sh" "$version" "$tmp/dist"
platform="$tmp/dist/et-platform_${version}_$(dpkg --print-architecture).deb"
driver="$tmp/dist/et-soc1-dkms_${version}_all.deb"
for package in "$platform" "$driver"; do
    test "$(dpkg-deb -f "$package" Version)" = "$version"
done
dpkg-deb -x "$platform" "$tmp/platform-root"
test "$(readlink "$tmp/platform-root/opt/et/bin/test-link")" = test-program
dpkg-deb -f "$platform" Depends | grep -q libc6
dpkg-deb -x "$driver" "$tmp/driver-root"
test "$(cat "$tmp/driver-root/usr/src/et-soc1-$version/VERSION")" = "$version"
grep -q "PACKAGE_VERSION=\"$version\"" "$tmp/driver-root/usr/src/et-soc1-$version/dkms.conf"
test -f "$tmp/driver-root/lib/udev/rules.d/50-et.rules"
echo 'Package metadata and contents passed.'
