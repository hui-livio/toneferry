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
    qt6-base qt6-multimedia qt6-multimedia-ffmpeg ffmpeg libpipewire quickjs-ng curl \
    noto-fonts noto-fonts-cjk

git submodule update --init third_party/iguana third_party/ormpp

if [[ ${1:-} == --fluent ]]; then
    if pacman -T 'fluent-qt>=1.13.1' >/dev/null; then
        exit 0
    else
        status=$?
        # Only an unsatisfied dependency permits the upstream fallback.
        if (( status != 127 )); then exit "$status"; fi
    fi
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    package=fluent-qt-1.13.1-2-x86_64.pkg.tar.zst
    curl --retry 3 -fsSL "https://github.com/calvinhxx/Fluent-Qt/releases/download/v1.13.1/$package" -o "$tmp/$package"
    echo "4559fd23b53a9853e8f3aab0f5c98a44119e6f08881a43a72a84bb98beb76de1  $tmp/$package" | sha256sum --check
    "${pacman_cmd[@]}" -U --needed "${confirm[@]}" "$tmp/$package"
fi
