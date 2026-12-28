#!/usr/bin/env bash
# Check a local download set without executing any of its contents.
set -euo pipefail
mode=()
if [[ ${1:-} == --release ]]; then
    mode=(--release)
    shift
fi
if [[ $# != 1 ]]; then
    echo "Usage: $0 [--release] DOWNLOAD_DIR" >&2
    exit 2
fi
bundle=$(realpath -e "$1")
cd "$(dirname "$0")/../.."
verify=scripts/prepare_arch_download.sh
"$verify" "${mode[@]}" --check "$bundle"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cp --reflink=auto "$bundle/"* "$work/"
(cd "$work" && sha256sum --strict --check SHA256SUMS)
reject() {
    if "$verify" "${mode[@]}" --check "$work" >"$work/error" 2>&1; then
        echo "Accepted inconsistent download set: $1" >&2
        exit 1
    fi
    if [[ -n ${2:-} ]] && ! grep -Fq "$2" "$work/error"; then
        echo "Unexpected rejection for $1" >&2
        cat "$work/error" >&2
        exit 1
    fi
}
for file in "$work/"*.pkg.tar.zst "$work/"{install-inventory.json,runtime.txt,sbom.cdx.json,dependencies.txt,relink.tar}; do
    size=$(stat -c %s "$file")
    printf x >> "$file"
    reject "${file##*/}"
    truncate -s "$size" "$file"
done
"$verify" "${mode[@]}" --check "$work"
packages=("$work/"*.pkg.tar.zst)
original=${packages[0]##*/}
reject_rehashed() {
    # Ensure the altered data reaches identity checks with a consistent checksum list.
    (
        cd "$work"
        sha256sum "$original" install-inventory.json runtime.txt sbom.cdx.json dependencies.txt relink.tar >SHA256SUMS
        sha256sum --quiet --strict --check SHA256SUMS
    )
    reject "$1" "$2"
    echo "Rejected $1"
}
reject_metadata() {
    local field=$1 change=$2 label=$3
    cp "$work"/original/{.PKGINFO,.BUILDINFO} "$work/"
    sed -i "$change" "$work/$field"
    bsdtar --zstd -cf "$work/$original" -C "$work" .PKGINFO .BUILDINFO "@$work/payload.tar"
    reject_rehashed "$label" "Invalid release metadata"
}
if (( ${#mode[@]} )); then
    python3 -B scripts/check_arch_package.py toneferry "$work/$original"
    mkdir "$work/original"
    for field in .PKGINFO .BUILDINFO; do
        bsdtar -xOf "$bundle/$original" "$field" >"$work/original/$field"
    done
    # Historical releases without a project URL remain available for offline replay.
    if grep -q '^url = .' "$work/original/.PKGINFO"; then
        bsdtar -cf "$work/payload.tar" --exclude=.PKGINFO --exclude=.BUILDINFO "@$bundle/$original"
        reject_metadata .BUILDINFO 's/^packager = /packager = Other /' 'inconsistent packager'
        reject_metadata .PKGINFO 's|^url = .*|url = https://example.invalid/toneferry|' 'wrong project URL'
        reject_metadata .PKGINFO '/^url = /d' 'missing project URL'
        reject_metadata .PKGINFO '/^url = /p' 'duplicate project URL'
        reject_metadata .PKGINFO '/^packager = /p' 'duplicate .PKGINFO packager'
        reject_metadata .BUILDINFO '/^packager = /p' 'duplicate .BUILDINFO packager'
        cp "$bundle/$original" "$work/"
        python3 -B - "$work" <<'PY'
import json
from pathlib import Path
import sys

work = Path(sys.argv[1])
bom = json.loads((work / "sbom.cdx.json").read_text())
app = bom["metadata"]["component"]
app["publisher"] = "Unverified Publisher"
(work / "publisher.json").write_text(json.dumps(bom))
del app["publisher"]
channel, = (prop for prop in app["properties"] if prop["name"] == "toneferry:arch:planned-releases")
channel["value"] = "https://example.invalid/releases"
(work / "channel.json").write_text(json.dumps(bom))
PY
        for change in publisher channel; do
            cp "$work/$change.json" "$work/sbom.cdx.json"
            reject_rehashed "altered SBOM $change" "SBOM differs from the release metadata"
        done
        cp "$bundle/sbom.cdx.json" "$bundle/SHA256SUMS" "$work/"
    fi
    other=()
    renamed=${original/toneferry-/toneferry-candidate-}
else
    other=(--release)
    renamed=${original/toneferry-candidate-/toneferry-}
fi
# Recompute the manifest after renaming. Only the embedded identity can catch the swap.
cp "$work/$original" "$work/$renamed"
reject 'mixed package channels'
rm "$work/$original"
sed -i "1s/  .*/  $renamed/" "$work/SHA256SUMS"
(cd "$work" && sha256sum --quiet --strict --check SHA256SUMS)
if "$verify" "${other[@]}" --check "$work" >"$work/error" 2>&1; then
    echo "Accepted renamed package" >&2
    exit 1
fi
grep -q 'Wrong package identity' "$work/error"
mv "$work/$renamed" "$work/$original"
cp "$bundle/SHA256SUMS" "$work/"
rm "$work/relink.tar"
sed -i '/  relink.tar$/d' "$work/SHA256SUMS"
reject 'missing archive and digest'
