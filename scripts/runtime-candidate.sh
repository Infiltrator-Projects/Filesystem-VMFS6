#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build locally only. This script has no publishing or installation path.
set -euo pipefail
cd "$(dirname "$0")/.."
lib=b30c84e3544629a14b84e9af04d61aa3161ee340
version=$(cat VERSION)
dpkg --validate-version "$version"
export SOURCE_DATE_EPOCH=1704067200
test "$(git -C Libraries rev-parse HEAD)" = "$lib"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
out=$(realpath -m -- "$1")
mkdir -p "$out" "$work/src/Libraries"
git -C Libraries archive "$lib" include tests/filesystem_reader_lifetime.h LICENSE |
    tar -x -C "$work/src/Libraries"
# Only include inputs consumed by the build, test and documentation steps.
# In particular, a locally supplied image or exported payload must stay out.
install -Dm644 Makefile "$work/src/Makefile"
for input in native/bytes.c native/filesystems/vmfs6/*.h native/filesystems/vmfs6/vmfs6.c tests/check-single-driver.sh tests/test_vmfs6.c tests/test_offline.c docs/VMFS6.pdf; do
    test -f "$input" && test ! -L "$input" || exit 1
    install -Dm644 "$input" "$work/src/$input"
done
printf '%s\n' "$version" > "$work/src/RUNTIME_VERSION"
tar --sort=name --owner=0 --group=0 --numeric-owner --mtime="@$SOURCE_DATE_EPOCH" \
    -C "$work/src" -cf - . | gzip -n > "$work/source.tgz"
run="$out/filesystem-vmfs6-$version-native-installer.run"
sha=$(sha256sum "$work/source.tgz" | cut -d' ' -f1)
sed "s/@ARCHIVE_HASH@/$sha/" scripts/runtime-installer.in > "$work/candidate"
cat "$work/source.tgz" >> "$work/candidate"
install -m 755 "$work/candidate" "$run"
"$run" --profile portable --system-package-mode --build-only --output "$out"
"$run" --profile aggressive --system-package-mode --build-only --output "$out"
test "$(dpkg-deb -f "$out/infiltrator-filesystem-vmfs6_${version}_amd64.deb" Version)" = "$version"
test "$(dpkg-deb -f "$out/infiltrator-filesystem-vmfs6_${version}+native1_amd64.deb" Version)" = "$version+native1"
