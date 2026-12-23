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
# The local rehearsal archive is unsigned. No system configuration or remote repositories.
printf '[options]\nArchitecture = auto\nLocalFileSigLevel = Optional\n' > "$work/pacman.conf"
isolated_pacman() {
    unshare --user --map-root-user --net -- pacman --config "$work/pacman.conf" \
        --root "$work/root" --dbpath "$work/db" --cachedir "$work/cache" \
        --logfile "$work/pacman.log" --noconfirm "$@"
}
for pass in first reinstall; do
    # Only the payload lives in this empty root. makepkg checks dependencies on the build host.
    isolated_pacman -Udd "$pkg"
    isolated_pacman -Qk toneferry-test-only
    python3 scripts/check_release_assets.py --build "$build" --stage "$work/root" \
        --local-codec --test-provider --inventory "$work/$pass.json"
    cmp "$bundle/install-inventory.json" "$work/$pass.json"
    isolated_pacman -R toneferry-test-only
    find "$work/root" -mindepth 1 ! -type d -print > "$work/remaining"
    [[ ! -s $work/remaining ]] || { cat "$work/remaining" >&2; exit 1; }
done
