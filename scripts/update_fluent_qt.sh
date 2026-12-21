#!/usr/bin/env bash
# Update only the local Arch SDK. The project's CI version remains pinned.
set -euo pipefail

if (( $# > 1 )) || [[ $# == 1 && $1 != --check ]]; then
    echo 'Usage: scripts/update_fluent_qt.sh [--check]' >&2
    exit 2
fi
if [[ ! -f /etc/arch-release || $(uname -m) != x86_64 ]]; then
    echo 'Requires Arch Linux x86_64.' >&2
    exit 1
fi

installed=$(pacman -Q fluent-qt)
current=${installed#fluent-qt }
repo=calvinhxx/Fluent-Qt
release=$(curl -fsSL --retry 3 --max-time 60 "https://api.github.com/repos/$repo/releases/latest" |
    python3 -c '
import json, re, sys
release = json.load(sys.stdin)
matches = []
for asset in release["assets"]:
    match = re.fullmatch(r"fluent-qt-(\d+\.\d+\.\d+)-(\d+)-x86_64\.pkg\.tar\.zst", asset["name"])
    if match and release["tag_name"] == "v" + match[1]:
        matches.append((match[1] + "-" + match[2], asset.get("digest") or ""))
if len(matches) != 1 or not re.fullmatch(r"sha256:[0-9a-f]{64}", matches[0][1]):
    sys.exit("Expected one matching Fluent-Qt SDK with a SHA-256 digest.")
print(*matches[0])
')
read -r latest digest <<< "$release"
echo "fluent-qt: installed $current, upstream $latest"
comparison=$(vercmp "$latest" "$current")
if [[ $comparison != 1 ]]; then
    echo 'No upgrade needed.'
    exit 0
fi
if [[ ${1:-} == --check ]]; then exit 0; fi

tmp=$(mktemp -d)
package="fluent-qt-$latest-x86_64.pkg.tar.zst"
trap 'unlink "$tmp/$package" 2>/dev/null || true; rmdir "$tmp"' EXIT
curl -fsSL --retry 3 --max-time 300 -o "$tmp/$package" \
    "https://github.com/$repo/releases/download/v${latest%-*}/$package"
printf '%s  %s\n' "${digest#sha256:}" "$tmp/$package" | sha256sum --check
if [[ $(pacman -Qp "$tmp/$package") != "fluent-qt $latest" ]]; then
    echo 'Unexpected SDK package name or version.' >&2
    exit 1
fi
installer=(pacman)
if (( EUID != 0 )); then installer=(sudo pacman); fi
"${installer[@]}" -U --needed "$tmp/$package"
pacman -T "fluent-qt>=$latest"
pacman -Q fluent-qt
