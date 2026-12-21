#!/usr/bin/env bash
# Diagnostic only. Pass a trusted local build because ldd invokes the loader.
set -euo pipefail
export LC_ALL=C
if [[ $# != 1 || ! -x $1 || ! -f $1 ]]; then
    echo "Usage: $0 /path/to/toneferry_desktop" >&2
    exit 2
fi
desktop=$(realpath "$1")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cat > "$tmp/query.cpp" <<'CPP'
#include <QAudioDevice>
#include <QCoreApplication>
#include <QMediaDevices>
#include <iostream>

int main(int argc, char **argv)
{
    QCoreApplication app{argc, argv};
    const auto outputs{QMediaDevices::audioOutputs()};
    std::cout << "outputs=" << outputs.size() << '\n';
}
CPP
pkg-config --modversion Qt6Multimedia
flags=$(pkg-config --cflags --libs Qt6Multimedia)
read -r -a qt_flags <<< "$flags"
c++ -std=c++23 -Wl,--as-needed "$tmp/query.cpp" -o "$tmp/query" "${qt_flags[@]}"

inspect() {
    local dynamic
    dynamic=$(readelf -d "$1")
    printf '%s\n' "$dynamic" | awk '/NEEDED/ && /Qt6(Network|Multimedia)/'
}

for binary in "$desktop" "$tmp/query"; do
    printf '\n%s direct dependencies (Qt Multimedia and Network)\n' "${binary##*/}"
    inspect "$binary"
    ldd "$binary" > "$tmp/libs"
    if grep -F 'not found' "$tmp/libs"; then
        echo 'Incomplete dependency closure' >&2
        exit 2
    fi
    echo 'Resolved libraries'
    awk '/libQt6(Network|Multimedia)\.so/ {print}' "$tmp/libs"
    multimedia=$(awk '$1 == "libQt6Multimedia.so.6" {print $3}' "$tmp/libs")
    if [[ -n $multimedia ]]; then
        echo 'Qt Multimedia direct dependencies (Qt Multimedia and Network)'
        inspect "$multimedia"
    fi
    if grep -q 'libQt6Network\.so' "$tmp/libs"; then
        echo 'Qt Network PRESENT'
    else
        echo 'Qt Network absent in ldd'
    fi
done

uname -r
echo "session=${XDG_SESSION_TYPE:-unset}"
timeout 10s "$tmp/query"
