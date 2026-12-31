#!/usr/bin/env bash
# Run in the Arch image while network access is still available.
set -euo pipefail
cd "$(dirname "$0")/.."
pacman -S --needed --noconfirm curl zip unzip tar base-devel
root=${1:?Expected a temporary vcpkg checkout path}
git init -q "$root"
# Version resolution can read historical port trees, including older boost-cmake revisions.
git -C "$root" fetch --no-tags https://github.com/microsoft/vcpkg.git "$(python3 -c 'import json; print(json.load(open("vcpkg.json"))["builtin-baseline"])')"
git -C "$root" checkout --detach FETCH_HEAD
"$root/bootstrap-vcpkg.sh" -disableMetrics
"$root/vcpkg" install --triplet x64-linux
