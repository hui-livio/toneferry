#!/usr/bin/env bash
# Repackage a locally built desktop only. Never install or publish this test package.
set -euo pipefail
if [[ $# != 3 ]]; then
    echo "Usage: $0 BUILD PLAYBACK_LIBS.txt NEW_OUTPUT_DIRECTORY" >&2
    exit 2
fi
build=$(realpath -e "$1")
playback=$(realpath -e "$2")
out=$(realpath -m "$3")
cd "$(dirname "$0")/.."
version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt")
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo 'Invalid project version' >&2; exit 1; }
[[ ! -e $out && ! -L $out ]] || { echo "Output already exists: $out" >&2; exit 1; }
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir "$work/stage" "$work/unpacked" "$work/recipe"
DESTDIR="$work/stage" cmake --install "$build" --prefix /usr --component ToneFerryDesktop

audit() {
    python3 scripts/check_release_assets.py --build "$build" --stage "$1" \
        --local-codec --test-provider --inventory "$2"
    python3 tools/check_runtime_dependencies.py "$1/usr/bin" --playback "$playback" \
        --local-only --require-phases | tee "$work/runtime.txt"
}

audit "$work/stage" "$work/before.json"
tar -cf "$work/recipe/desktop.tar" -C "$work/stage" usr
digest=$(sha256sum "$work/recipe/desktop.tar")
sed -e "s/@VERSION@/$version/" -e "s/@SHA256@/${digest%% *}/" \
    packaging/arch/PKGBUILD.in > "$work/recipe/PKGBUILD"
(
    cd "$work/recipe"
    export PKGDEST="$PWD" SRCDEST="$PWD" BUILDDIR="$PWD" PKGEXT=.pkg.tar.zst
    makepkg --nosign --noconfirm
)
packages=("$work"/recipe/toneferry-test-only-*.pkg.tar.zst)
[[ ${#packages[@]} == 1 && -f ${packages[0]} ]] || { echo 'Expected one test package' >&2; exit 1; }
pkg=${packages[0]}
bsdtar -xf "$pkg" -C "$work/unpacked"
audit "$work/unpacked" "$work/install-inventory.json"
cmp "$work/before.json" "$work/install-inventory.json"
pacman -Qip "$pkg" > "$work/package-info.txt"
bsdtar -xOf "$pkg" .PKGINFO | sed -n 's/^depend = //p' > "$work/depends"
mapfile -t depends < "$work/depends"
(( ${#depends[@]} > 0 )) || { echo 'Missing package dependencies' >&2; exit 1; }
pacman -Q -- "${depends[@]}" > "$work/dependencies.txt"
python3 -B scripts/arch_sbom.py --build "$build" --package "$pkg" --stage "$work/unpacked" \
    --report "$work/runtime.txt" > "$work/sbom.cdx.json"
mkdir -- "$out"
cp "$work/sbom.cdx.json" "$work/runtime.txt" "$out/"
cp "$work/package-info.txt" "$work/dependencies.txt" "$out/"
cp "$work/install-inventory.json" "$work/recipe/PKGBUILD" "$out/"
cp "$pkg" "$out/"
(cd "$out" && sha256sum "${pkg##*/}" install-inventory.json > SHA256SUMS)
echo "TEST SIGNER ONLY - NOT FOR DISTRIBUTION. Evidence in $out"
