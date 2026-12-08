#!/usr/bin/env bash
set -euo pipefail

cmake=$1 desktop_build=$2 config=$3 bindir=$4 runner=$5 signed=$6
shift 6
if (( $# == 0 )); then set -- '[installed-runtime]'; fi
root=$(mktemp -d)
[[ $root == /* ]] || root=$PWD/$root
trap 'rm -rf -- "$root"' EXIT
DESTDIR="$root/stage" "$cmake" --install "$desktop_build" --config "$config" --prefix /usr --component ToneFerryDesktop
[[ $bindir == /* ]] || bindir=/usr/$bindir
bin="$root/stage$bindir"
for exe in toneferry_desktop toneferry_quickjs_startup_worker; do
    [[ -x "$bin/$exe" ]] || { echo "Missing installed executable: $bin/$exe" >&2; exit 1; }
done

mkdir -m 700 "$root/home" "$root/runtime" "$root/tmp"
cd "$root/home"
env -i HOME="$PWD" TMPDIR="$root/tmp" XDG_RUNTIME_DIR="$root/runtime" QT_QPA_PLATFORM=offscreen \
    QT_AUDIO_BACKEND=pulseaudio PULSE_SERVER=unix:/dev/null \
    TONEFERRY_TEST_INSTALL_BIN="$bin" TONEFERRY_TEST_SIGNED_DESKTOP="$signed" \
    "$runner" "$@"
