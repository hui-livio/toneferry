#!/usr/bin/env bash
set -euo pipefail

confirm=()
if [[ ${1:-} == --noconfirm ]]; then
    confirm=(--noconfirm)
    shift
fi
if (( $# > 1 )) || [[ $# == 1 && $1 != --fluent ]]; then
    echo 'Usage: scripts/install_arch_deps.sh [--noconfirm] [--fluent]' >&2
    exit 2
fi
if [[ ! -f /etc/arch-release ]]; then
    echo 'This installer requires Arch Linux.' >&2
    exit 1
fi
cd "$(dirname "$0")/.."

# Only package installation needs privileges; keep the checkout owned by the caller.
pacman_cmd=(pacman)
if (( EUID != 0 )); then
    pacman_cmd=(sudo pacman)
fi
"${pacman_cmd[@]}" -Syu --needed "${confirm[@]}" base-devel git cmake ninja clang llvm compiler-rt python \
    pkgconf util-linux util-linux-libs sqlite catch2 libsodium libzip libarchive \
    dbus qt6-base qt6-multimedia qt6-multimedia-ffmpeg ffmpeg libpipewire quickjs-ng curl \
    noto-fonts noto-fonts-cjk

git submodule update --init third_party/iguana third_party/ormpp

if [[ ${1:-} == --fluent ]]; then
    sdk_version=1.13.3-2
    requirement="fluent-qt>=${sdk_version%-*}"
    if [[ ${GITHUB_ACTIONS:-} == true ]]; then
        requirement="fluent-qt=$sdk_version"
    fi
    if pacman -T "$requirement" >/dev/null; then
        exit 0
    else
        status=$?
        # Only an unsatisfied dependency permits the upstream fallback.
        if (( status != 127 )); then exit "$status"; fi
    fi
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    package="fluent-qt-${sdk_version}-x86_64.pkg.tar.zst"
    curl --retry 3 -fsSL "https://github.com/calvinhxx/Fluent-Qt/releases/download/v${sdk_version%-*}/$package" -o "$tmp/$package"
    echo "210947051a25d2efac66dad5edfcc6f6991ee42129903969cfa1d6cb1a0004f5  $tmp/$package" | sha256sum --check
    "${pacman_cmd[@]}" -U --needed "${confirm[@]}" "$tmp/$package"
    pacman -T "$requirement"
fi
