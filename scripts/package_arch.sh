#!/usr/bin/env bash
# Build an unsigned local archive. Package signing is a separate, explicit operation.
set -euo pipefail
if [[ $# != 4 || ( $1 != --test && $1 != --candidate && $1 != --release ) ]]; then
    echo "Usage: $0 --test|--candidate|--release BUILD PLAYBACK_LIBS.txt NEW_OUTPUT_DIRECTORY" >&2
    exit 2
fi
mode=$1
shift
build=$(realpath -e "$1")
playback=$(realpath -e "$2")
out=$(realpath -m "$3")
cd "$(dirname "$0")/.."
if [[ $mode != --test ]]; then
    grep -qx 'TONEFERRY_OFFICIAL_PROVIDER:BOOL=ON' "$build/CMakeCache.txt" || {
        echo "$mode requires the official-release build" >&2
        exit 1
    }
    if [[ $mode == --release ]]; then
        grep -qx 'CMAKE_BUILD_TYPE:STRING=Release' "$build/CMakeCache.txt"
        name=toneferry
    else
        name=toneferry-candidate
    fi
    signer=(--provider-pin "$(cat keys/official-plugin.pub)")
else
    name=toneferry-test-only
    signer=(--test-provider)
fi
description="ToneFerry offline desktop rehearsal ($name) - DO NOT DISTRIBUTE"
project_url=''
commit_field=''
identity=()
if [[ $mode == --release ]]; then
    description='ToneFerry offline desktop music player'
    project_url='https://github.com/hui-livio/toneferry'
    commit=$(git rev-parse --verify HEAD)
    git diff --quiet "$commit" -- || { echo 'Commit tracked changes before release packaging' >&2; exit 1; }
    commit_field="xdata=('toneferry-commit=$commit')"
    identity=(--commit "$commit")
fi
conflicts=()
for other in toneferry toneferry-candidate toneferry-test-only; do
    if [[ $name != "$other" ]]; then conflicts+=("$other"); fi
done
version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt")
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo 'Invalid project version' >&2; exit 1; }
[[ ! -e $out && ! -L $out ]] || { echo "Output already exists: $out" >&2; exit 1; }
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir "$work/stage" "$work/unpacked" "$work/recipe"
DESTDIR="$work/stage" cmake --install "$build" --prefix /usr --component ToneFerryDesktop

audit() {
    python3 scripts/check_release_assets.py --build "$build" --stage "$1" \
        --local-codec "${signer[@]}" --inventory "$2"
    python3 tools/check_runtime_dependencies.py "$1/usr/bin" --playback "$playback" \
        --local-only --require-phases | tee "$work/runtime.txt"
}

audit "$work/stage" "$work/before.json"
tar -cf "$work/recipe/desktop.tar" -C "$work/stage" usr
digest=$(sha256sum "$work/recipe/desktop.tar")
sed -e "s/@NAME@/$name/" -e "s/@VERSION@/$version/" -e "s/@SHA256@/${digest%% *}/" \
    -e "s/@DESCRIPTION@/$description/" -e "s/@CONFLICTS@/${conflicts[*]}/" -e "s|@PROJECT_URL@|$project_url|" \
    -e "s/@COMMIT_FIELD@/$commit_field/" packaging/arch/PKGBUILD.in > "$work/recipe/PKGBUILD"
(
    cd "$work/recipe"
    export PKGDEST="$PWD" SRCDEST="$PWD" BUILDDIR="$PWD" PKGEXT=.pkg.tar.zst
    makepkg --nosign --noconfirm
)
packages=("$work/recipe/$name"-*.pkg.tar.zst)
[[ ${#packages[@]} == 1 && -f ${packages[0]} ]] || { echo 'Expected one package' >&2; exit 1; }
pkg=${packages[0]}
python3 -B scripts/check_arch_package.py "$name" "$pkg" --build "$build" "${identity[@]}"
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
if [[ $mode == --release ]]; then
    if [[ $(git rev-parse --verify HEAD) != "$commit" ]] || ! git diff --quiet "$commit" --; then
        echo 'Checkout changed during release packaging' >&2
        exit 1
    fi
fi
mkdir -- "$out"
cp "$work/sbom.cdx.json" "$work/runtime.txt" "$out/"
cp "$work/package-info.txt" "$work/dependencies.txt" "$out/"
cp "$work/install-inventory.json" "$work/recipe/PKGBUILD" "$out/"
cp "$pkg" "$out/"
(cd "$out" && sha256sum "${pkg##*/}" install-inventory.json > SHA256SUMS)
echo "Unsigned $name ($mode), local validation only. Evidence in $out"
