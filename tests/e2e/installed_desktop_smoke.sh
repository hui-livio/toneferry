#!/usr/bin/env bash
set -euo pipefail

cmake=$1 desktop_build=$2 config=$3 bindir=$4 runner=$5 signed=$6
shift 6
# Only acceptance playback may connect to the operator's explicitly selected PipeWire server.
audio_env=(QT_AUDIO_BACKEND=pulseaudio PULSE_SERVER=unix:/dev/null)
if [[ ${1-} == --pipewire ]]; then
    shift
    socket=${TONEFERRY_TEST_PIPEWIRE_SOCKET-}
    if [[ $socket == /* ]]; then
        audio_env=(QT_AUDIO_BACKEND=pipewire PULSE_SERVER=unix:/dev/null "PIPEWIRE_RUNTIME_DIR=$(dirname -- "$socket")"
                   "PIPEWIRE_REMOTE=$(basename -- "$socket")" "TONEFERRY_TEST_PIPEWIRE_SOCKET=$socket")
    fi
fi
root=$(mktemp -d)
[[ $root == /* ]] || root=$PWD/$root
trap 'rm -rf -- "$root"' EXIT
if [[ -v TONEFERRY_TEST_ARCH_PACKAGE || -v TONEFERRY_TEST_ARCH_SHA256 ]]; then
    # Each case gets its own copy, including the missing-provider and invalid-signature cases.
    [[ $signed == 1 && $bindir == bin && ${TONEFERRY_TEST_ARCH_PACKAGE:-} == /* &&
       ${TONEFERRY_TEST_ARCH_SHA256:-} =~ ^[0-9a-f]{64}$ ]] || {
        echo "Expected a signed desktop configuration, absolute package path and frozen SHA-256" >&2
        exit 1
    }
    mkdir "$root/stage"
    cp -- "$TONEFERRY_TEST_ARCH_PACKAGE" "$root/desktop.pkg.tar.zst"
    digest=$(sha256sum <"$root/desktop.pkg.tar.zst")
    [[ ${digest%% *} == "$TONEFERRY_TEST_ARCH_SHA256" ]] || { echo 'Arch package changed' >&2; exit 1; }
    bsdtar -xf "$root/desktop.pkg.tar.zst" -C "$root/stage" usr
    echo "ToneFerry Arch package SHA-256: ${digest%% *}"
else
    DESTDIR="$root/stage" "$cmake" --install "$desktop_build" --config "$config" --prefix /usr --component ToneFerryDesktop
fi
[[ $bindir == /* ]] || bindir=/usr/$bindir
bin="$root/stage$bindir"
for exe in toneferry toneferry_desktop toneferry_quickjs_startup_worker; do
    [[ -x "$bin/$exe" ]] || { echo "Missing installed executable: $bin/$exe" >&2; exit 1; }
done
[[ $(readlink -- "$bin/toneferry") == toneferry_desktop ]] || {
    echo "Expected a relocatable toneferry link to the installed toneferry_desktop" >&2
    exit 1
}

# Exercise the installed association, including builds with a custom CMAKE_INSTALL_DATADIR.
mapfile -d '' -t entries < <(find "$root/stage" -type f -path '*/applications/io.github.hui_livio.ToneFerry.desktop' -print0)
[[ ${#entries[@]} == 1 ]] || { echo "Expected one installed ToneFerry desktop entry" >&2; exit 1; }
declare -A required=([Type]=Application [Exec]='toneferry %U' [TryExec]=toneferry [MimeType]='audio/flac;')
section=
while IFS= read -r line || [[ -n $line ]]; do
    if [[ $line == \[*\] ]]; then
        section=$line
    elif [[ $section == '[Desktop Entry]' && $line =~ ^(Type|Exec|TryExec|MimeType)= ]]; then
        key=${line%%=*}
        [[ $line == "$key=${required[$key]-}" && -v required[$key] ]] || {
            echo "Invalid or duplicate desktop entry field: $key" >&2
            exit 1
        }
        unset 'required[$key]'
    fi
done < "${entries[0]}"
[[ ${#required[@]} == 0 ]] || { echo "Missing desktop entry fields: ${!required[*]}" >&2; exit 1; }

# A missing package in a signed installation must fail even if a build-tree copy still exists.
mapfile -d '' -t archives < <(find "$root/stage" -name local-provider.zip -print0)
[[ ${#archives[@]} == "$signed" ]] || { echo "Unexpected installed provider count" >&2; exit 1; }
if [[ $signed == 1 ]]; then
    package=${archives[0]}
    version_dir=${package%/*}
    source_dir=${version_dir%/*}
    [[ -f $package && ! -L $package && $source_dir == */toneferry/plugins/local-file &&
       $(readlink -- "$source_dir/distributed") == "${version_dir##*/}" ]]
    if [[ ${1-} == --provider-slots ]]; then
        "$runner" -B "$2" "$bin/toneferry" "$package"
        exit 0
    fi
    if [[ ${1-} == --remove-provider ]]; then
        shift
        rm -- "$package"
        signed=0
    elif [[ ${1-} == --invalid-signature ]]; then
        shift
        # Keep a readable archive and change only the signature in the private install.
        "$1" - "$package" <<'PYTHON'
import json
import sys
import zipfile

path = sys.argv[1]
with zipfile.ZipFile(path) as archive:
    files = [(entry, archive.read(entry)) for entry in archive.infolist()]
with zipfile.ZipFile(path, "w") as archive:
    for entry, content in files:
        if entry.filename == "signature.json":
            record = json.loads(content)
            signature = record["signature"]
            record["signature"] = ("A" if signature[0] != "A" else "B") + signature[1:]
            content = json.dumps(record, separators=(",", ":")).encode()
        archive.writestr(entry, content)
PYTHON
        shift
        signed=0
    fi
fi
if [[ ${1-} == --open-files ]]; then
    shift
    exec_test=("$runner" -B "$1" "$bin/toneferry" "$2")
    if [[ ${3-} == --playback ]]; then exec_test+=(--playback); fi
    "${exec_test[@]}"
    exit 0
fi
if (( $# == 0 )); then set -- '[installed-runtime]'; fi

# Check the launcher's direct dependencies separately from Qt Multimedia's runtime closure.
if [[ $(uname -s) == Linux ]]; then
    dynamic=$(LC_ALL=C readelf -d "$bin/toneferry")
    if [[ $dynamic == *"Shared library: [libQt6Network.so"* ]]; then
        echo "Unexpected direct Qt Network dependency in toneferry" >&2
        exit 1
    fi
fi

mkdir -m 700 "$root/home" "$root/runtime" "$root/tmp"
cd "$root/home"
env -i HOME="$PWD" TMPDIR="$root/tmp" XDG_RUNTIME_DIR="$root/runtime" QT_QPA_PLATFORM=offscreen \
    "${audio_env[@]}" \
    TONEFERRY_TEST_INSTALL_BIN="$bin" TONEFERRY_TEST_SIGNED_DESKTOP="$signed" \
    "$runner" "$@"
