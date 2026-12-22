#!/usr/bin/env bash
# Update only the local Arch SDK. The project's CI version remains pinned.
set -euo pipefail

requested=''
if (( $# )) && [[ $1 =~ ^v?[0-9]+\.[0-9]+\.[0-9]+(-[0-9]+)?$ ]]; then
    requested=${1#v}
    shift
fi
if (( $# > 1 )) || [[ $# == 1 && $1 != --check ]]; then
    echo 'Usage: scripts/update_fluent_qt.sh [VERSION[-PKGREL]] [--check]' >&2
    exit 2
fi
if [[ ! -f /etc/arch-release || $(uname -m) != x86_64 ]]; then
    echo 'Requires Arch Linux x86_64.' >&2
    exit 1
fi

installed=$(pacman -Q fluent-qt)
current=${installed#fluent-qt }
repo=calvinhxx/Fluent-Qt
version=${requested%-*}
if [[ -z $version ]]; then
    tag=$(curl -fsSL --retry 3 --max-time 60 -o /dev/null -w '%{url_effective}' \
        "https://github.com/$repo/releases/latest")
    version=${tag##*/v}
    if [[ ! $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
        echo "Unexpected latest release URL: $tag" >&2
        exit 1
    fi
fi

# GitHub publishes the package name and digest together on the release assets page.
release=$(curl -fsSL --retry 3 --max-time 60 \
    "https://github.com/$repo/releases/expanded_assets/v$version" |
    python3 -c '
from html.parser import HTMLParser
import re, sys

version, requested = sys.argv[1:]
matches = []

class Assets(HTMLParser):
    def handle_starttag(self, tag, attrs):
        if tag != "clipboard-copy":
            return
        fields = dict(attrs)
        match = re.fullmatch(
            r"Copy to clipboard digest for fluent-qt-(\d+\.\d+\.\d+)-(\d+)-x86_64\.pkg\.tar\.zst",
            fields.get("aria-label") or "")
        if not match or match[1] != version:
            return
        package = f"{version}-{match[2]}"
        if requested in ("", version, package):
            matches.append((package, fields.get("value") or ""))

Assets().feed(sys.stdin.read())
if len(matches) != 1 or not re.fullmatch(r"sha256:[0-9a-f]{64}", matches[0][1]):
    sys.exit(f"Expected one Fluent-Qt SDK with SHA-256 for {requested or version}.")
print(*matches[0])
' "$version" "$requested")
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
