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
        # The worker requires matching 0.18.0 headers and runtime, even after Arch rolls forward.
        status=0
        pacman -T 'quickjs-ng=0.18.0-1' >/dev/null || status=$?
        if (( status != 0 )); then
            if (( status != 127 )); then exit "$status"; fi
            package=quickjs-ng-0.18.0-1-x86_64.pkg.tar.zst
            curl --retry 3 -fsSL "https://archive.archlinux.org/packages/q/quickjs-ng/$package" -o "$RUNNER_TEMP/$package"
            echo "d7cbafd0556058a04b644dd5977ae3a6ba21831b4060764ad4d3a0f60fa37a3e  $RUNNER_TEMP/$package" | sha256sum --check
            pacman -U --needed --noconfirm "$RUNNER_TEMP/$package"
            pacman -T 'quickjs-ng=0.18.0-1'
        fi
        ;;
    *)
        echo 'Usage: scripts/ci_arch.sh base|full-desktop' >&2
        exit 2
        ;;
esac

python3 -m venv "$RUNNER_TEMP/cmake-tools"
"$RUNNER_TEMP/cmake-tools/bin/pip" install --only-binary=:all: cmake==4.5.1
echo "$RUNNER_TEMP/cmake-tools/bin" >> "$GITHUB_PATH"
