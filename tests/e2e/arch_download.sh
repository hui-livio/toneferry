#!/usr/bin/env bash
# Check a local download set without executing any of its contents.
set -euo pipefail
if [[ $# != 1 ]]; then
    echo "Usage: $0 DOWNLOAD_DIR" >&2
    exit 2
fi
bundle=$(realpath -e "$1")
cd "$(dirname "$0")/../.."
verify=scripts/prepare_arch_download.sh
"$verify" --check "$bundle"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cp --reflink=auto "$bundle/"* "$work/"
(cd "$work" && sha256sum --strict --check SHA256SUMS)
reject() {
    if "$verify" --check "$work" >/dev/null 2>&1; then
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
"$verify" --check "$work"
rm "$work/relink.tar"
sed -i '/  relink.tar$/d' "$work/SHA256SUMS"
reject 'missing archive and digest'
