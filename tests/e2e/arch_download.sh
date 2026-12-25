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
    if "$verify" "${mode[@]}" --check "$work" >/dev/null 2>&1; then
        echo "Accepted inconsistent download set: $1" >&2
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
# Recompute the manifest after renaming. Only the embedded identity can catch the swap.
packages=("$work/"*.pkg.tar.zst)
original=${packages[0]##*/}
if (( ${#mode[@]} )); then
    other=()
    renamed=${original/toneferry-/toneferry-candidate-}
else
    other=(--release)
    renamed=${original/toneferry-candidate-/toneferry-}
fi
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
