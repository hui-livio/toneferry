#!/usr/bin/env bash
# Exercise only the local test package in a disposable pacman root and database.
set -euo pipefail
umask 022
if [[ $# != 2 && $# != 3 ]]; then
    echo "Usage: $0 BUILD PACKAGE_DIRECTORY [REHEARSAL_FINGERPRINT]" >&2
    exit 2
fi
build=$(realpath -e "$1")
bundle=$(realpath -e "$2")
cd "$(dirname "$0")/../.."
name=toneferry-test-only
signer=(--test-provider)
if [[ $# == 3 ]]; then
    [[ $3 =~ ^[A-F0-9]{40}$ ]] || exit 1
    name=toneferry-candidate
    signer=(--provider-pin "$(cat keys/official-plugin.pub)")
fi
packages=("$bundle/$name"-*.pkg.tar.zst)
[[ ${#packages[@]} == 1 && -f ${packages[0]} ]] || exit 1
pkg=${packages[0]}
(cd "$bundle" && sha256sum "${pkg##*/}" install-inventory.json | cmp SHA256SUMS -)

work=$(mktemp -d /tmp/toneferry-install.XXXXXXXX)
export GNUPGHOME="$work/verify"
mkdir -m 700 "$GNUPGHOME"
cleanup() {
    gpgconf --kill all || :
    rm -rf -- "$work"
}
trap cleanup EXIT
mkdir "$work/root" "$work/db" "$work/cache"
# Copy real installed-package records, never the host's lock, sync databases or configuration.
# This checks dependency resolution only. The temporary root has no system libraries.
host_db=$(pacman-conf DBPath)
cp -RL -- "$host_db/local" "$work/db/"
policy=Optional
if [[ $name == toneferry-candidate ]]; then
    policy=Required
    gpg --batch --import "$bundle/rehearsal.gpg"
    [[ $(gpg --batch --with-colons --list-keys | awk -F: '$1=="fpr" {print $10}') == "$3" ]] || {
        echo "Unexpected rehearsal signer" >&2
        exit 1
    }
    printf '%s:6:\n' "$3" | gpg --batch --import-ownertrust
    gpg --batch --assert-signer "$3" --verify "$pkg.sig" "$pkg"
    gpg --batch --assert-signer "$3" --verify "$bundle/EVIDENCE.sha256.sig" "$bundle/EVIDENCE.sha256"
    (cd "$bundle" && sha256sum "${pkg##*/}" install-inventory.json runtime.txt sbom.cdx.json dependencies.txt relink.tar \
        | cmp EVIDENCE.sha256 -)
fi
printf '[options]\nArchitecture = auto\nLocalFileSigLevel = %s\nGPGDir = %s\n' "$policy" "$GNUPGHOME" > "$work/pacman.conf"
isolated_pacman() {
    LC_ALL=C unshare --user --map-root-user --net -- pacman --config "$work/pacman.conf" \
        --root "$work/root" --dbpath "$work/db" --cachedir "$work/cache" \
        --logfile "$work/pacman.log" --noconfirm "$@"
}
assert_no_payload() {
    find "$work/root" -mindepth 1 ! -type d -print > "$work/remaining"
    [[ ! -s $work/remaining ]] || { cat "$work/remaining" >&2; exit 1; }
    isolated_pacman -Qq > "$work/installed"
    if grep -Fxq "$name" "$work/installed"; then
        echo "Unexpected $name package record" >&2
        exit 1
    fi
}

isolated_pacman -Dk
assert_no_payload
[[ $(bsdtar -xOf "$pkg" .PKGINFO | sed -n 's/^pkgname = //p') == "$name" ]]
if [[ $name == toneferry-candidate ]]; then
    # Exercise pacman itself before testing any successful install.
    copy="$work/${pkg##*/}"
    cp "$pkg" "$copy"
    if isolated_pacman -U "$copy" > "$work/missing" 2>&1; then
        echo "Accepted unsigned package" >&2
        exit 1
    fi
    grep -F 'missing required signature' "$work/missing" || { cat "$work/missing" >&2; exit 1; }
    assert_no_payload
    cp "$pkg.sig" "$copy.sig"
    printf x >> "$copy"
    if isolated_pacman -U "$copy" > "$work/changed" 2>&1; then
        echo "Accepted changed package" >&2
        exit 1
    fi
    grep -F 'PGP signature' "$work/changed" || { cat "$work/changed" >&2; exit 1; }
    assert_no_payload
fi
# Qt loads SVG dynamically. Removing just this record must block installation before any write.
svg=$(isolated_pacman -Q qt6-svg)
record="$work/db/local/${svg/ /-}"
mv -- "$record" "$work/withheld"
if isolated_pacman -U "$pkg" > "$work/rejection" 2>&1; then
    echo "Installation succeeded without qt6-svg" >&2
    exit 1
fi
grep -F "unable to satisfy dependency 'qt6-svg' required by $name" "$work/rejection" \
    || { cat "$work/rejection" >&2; exit 1; }
assert_no_payload
mv -- "$work/withheld" "$record"

for pass in first reinstall; do
    isolated_pacman -U "$pkg"
    isolated_pacman -Dk
    isolated_pacman -Qk "$name"
    python3 scripts/check_release_assets.py --build "$build" --stage "$work/root" \
        --local-codec "${signer[@]}" --inventory "$work/$pass.json"
    cmp "$bundle/install-inventory.json" "$work/$pass.json"
    isolated_pacman -R "$name"
    assert_no_payload
done
