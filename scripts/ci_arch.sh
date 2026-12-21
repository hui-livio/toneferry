#!/usr/bin/env bash
# Called in an Arch job immediately after the pre-checkout system upgrade.
set -euo pipefail
: "${RUNNER_TEMP:?}" "${GITHUB_PATH:?}"
cd "$(dirname "$0")/.."
case "${1:-}" in
    base)
        pacman -S --needed --noconfirm ninja clang llvm compiler-rt sqlite \
            pkgconf util-linux-libs catch2 libsodium libzip libarchive
        ;;
    full-desktop)
        TONEFERRY_CI_ARCH_UPGRADED=1 ./scripts/install_arch_deps.sh --noconfirm --fluent
        ;;
    *)
        echo 'Usage: scripts/ci_arch.sh base|full-desktop' >&2
        exit 2
        ;;
esac

python3 -m venv "$RUNNER_TEMP/cmake-tools"
"$RUNNER_TEMP/cmake-tools/bin/pip" install --only-binary=:all: cmake==4.5.1
echo "$RUNNER_TEMP/cmake-tools/bin" >> "$GITHUB_PATH"
