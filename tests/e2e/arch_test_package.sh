#!/usr/bin/env bash
# Exercise only the local test package in a disposable pacman root and database.
set -euo pipefail
if [[ $# != 2 ]]; then
    echo "Usage: $0 BUILD PACKAGE_DIRECTORY" >&2
    exit 2
fi
build=$(realpath -e "$1")
bundle=$(realpath -e "$2")
cd "$(dirname "$0")/../.."
packages=("$bundle"/toneferry-test-only-*.pkg.tar.zst)
[[ ${#packages[@]} == 1 && -f ${packages[0]} ]] || exit 1
pkg=${packages[0]}
(cd "$bundle" && sha256sum "${pkg##*/}" install-inventory.json | cmp SHA256SUMS -)
[[ $(pacman -Qqp "$pkg") == toneferry-test-only ]]
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir "$work/root" "$work/db" "$work/cache"
# Copy real installed-package records, never the host's lock, sync databases or configuration.
# This checks dependency resolution only. The temporary root has no system libraries.
host_db=$(pacman-conf DBPath)
cp -RL -- "$host_db/local" "$work/db/"
# The local rehearsal archive is unsigned. No system configuration or remote repositories.
printf '[options]\nArchitecture = auto\nLocalFileSigLevel = Optional\n' > "$work/pacman.conf"
isolated_pacman() {
    LC_ALL=C unshare --user --map-root-user --net -- pacman --config "$work/pacman.conf" \
        --root "$work/root" --dbpath "$work/db" --cachedir "$work/cache" \
        --logfile "$work/pacman.log" --noconfirm "$@"
}
assert_no_payload() {
    find "$work/root" -mindepth 1 ! -type d -print > "$work/remaining"
    [[ ! -s $work/remaining ]] || { cat "$work/remaining" >&2; exit 1; }
    isolated_pacman -Qq > "$work/installed"
    if grep -Fxq toneferry-test-only "$work/installed"; then
        echo "Unexpected toneferry-test-only package record" >&2
        exit 1
    fi
}

isolated_pacman -Dk
assert_no_payload
# Qt loads SVG dynamically. Removing just this record must block installation before any write.
svg=$(isolated_pacman -Q qt6-svg)
record="$work/db/local/${svg/ /-}"
mv -- "$record" "$work/withheld"
if isolated_pacman -U "$pkg" > "$work/rejection" 2>&1; then
    echo "Installation succeeded without qt6-svg" >&2
    exit 1
fi
grep -F "unable to satisfy dependency 'qt6-svg' required by toneferry-test-only" "$work/rejection" \
    || { cat "$work/rejection" >&2; exit 1; }
assert_no_payload
mv -- "$work/withheld" "$record"

for pass in first reinstall; do
    isolated_pacman -U "$pkg"
    isolated_pacman -Dk
    isolated_pacman -Qk toneferry-test-only
    python3 scripts/check_release_assets.py --build "$build" --stage "$work/root" \
        --local-codec --test-provider --inventory "$work/$pass.json"
    cmp "$bundle/install-inventory.json" "$work/$pass.json"
    isolated_pacman -R toneferry-test-only
    assert_no_payload
done
