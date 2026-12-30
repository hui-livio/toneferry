#!/usr/bin/env bash
# Assemble local D-042 download files without signing or publishing them.
set -euo pipefail
name=toneferry-candidate
if [[ ${1:-} == --release ]]; then
    name=toneferry
    shift
fi
checker=$(realpath "$(dirname "$0")/check_arch_package.py")
manifest() (
    cd "$1"
    packages=(*.pkg.tar.zst)
    [[ ${#packages[@]} == 1 && -f ${packages[0]} ]] || exit 1
    python3 -B "$checker" "$name" "${packages[0]}" --sbom sbom.cdx.json
    sha256sum "${packages[0]}" install-inventory.json runtime.txt sbom.cdx.json dependencies.txt relink.tar
)

if [[ $# == 2 && $1 == --check ]]; then
    # Reconstruct the required list so deleting a file and its line also fails.
    manifest "$2" | cmp "$2/SHA256SUMS" -
    exit 0
fi
if [[ $# != 4 ]]; then
    echo "Usage: $0 [--release] OFFICIAL_BUILD PACKAGE_DIR FFMPEG_SOURCE NEW_DOWNLOAD_DIR | [--release] --check DOWNLOAD_DIR" >&2
    exit 2
fi
build=$(realpath -e "$1")
bundle=$(realpath -e "$2")
source=$(realpath -e "$3")
out=$(realpath -m "$4")
cd "$(dirname "$0")/.."
grep -qx 'TONEFERRY_OFFICIAL_PROVIDER:BOOL=ON' "$build/CMakeCache.txt"
[[ ! -e $out && ! -L $out ]] || exit 1
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir "$work/stage" "$work/files"
cp "$bundle"/*.pkg.tar.zst "$bundle"/{install-inventory.json,runtime.txt,sbom.cdx.json,dependencies.txt} "$work/files/"
packages=("$work/files"/*.pkg.tar.zst)
[[ ${#packages[@]} == 1 ]] || exit 1
pkg=${packages[0]##*/}
python3 -B "$checker" "$name" "${packages[0]}" --build "$build"
(cd "$work/files" && sha256sum "$pkg" install-inventory.json | cmp "$bundle/SHA256SUMS" -)
bsdtar -xf "${packages[0]}" -C "$work/stage"
python3 -B scripts/check_release_assets.py --build "$build" --stage "$work/stage" \
    --local-codec --provider-pin "$(cat keys/official-plugin.pub)" --inventory "$work/inventory.json"
cmp "$work/files/install-inventory.json" "$work/inventory.json"
mapfile -t depends < <(sed -n 's/^depend = //p' "$work/stage/.PKGINFO")
(( ${#depends[@]} > 0 ))
pacman -Q -- "${depends[@]}" | cmp "$work/files/dependencies.txt" -
python3 -B scripts/arch_sbom.py --build "$build" --package "${packages[0]}" --stage "$work/stage" \
    --report "$work/files/runtime.txt" | cmp "$work/files/sbom.cdx.json" -
python3 -B scripts/check_ffmpeg_relink.py --build "$build" --stage "$work/stage" \
    --source "$source" --export "$work/relink" > "$work/relink-report.json"
tar -C "$work" -cf "$work/files/relink.tar" relink
manifest "$work/files" > "$work/files/SHA256SUMS"
# Recheck the checkout and cache after the potentially lengthy relink, before exposing any output.
if [[ $name == toneferry ]]; then
    python3 -B "$checker" "$name" "${packages[0]}" --build "$build"
fi
mkdir -m 700 -- "$out"
cp "$work/files/"* "$out/"
manifest "$out" | cmp "$out/SHA256SUMS" -
