#!/usr/bin/env bash
# Rehearsal only. No default keyring, account signing key or system package database.
set -euo pipefail
if [[ $# != 4 ]]; then
    echo "Usage: $0 OFFICIAL_BUILD CANDIDATE_DIR FFMPEG_SOURCE NEW_REHEARSAL_DIR" >&2
    exit 2
fi
build=$(realpath -e "$1")
bundle=$(realpath -e "$2")
source=$(realpath -e "$3")
out=$(realpath -m "$4")
cd "$(dirname "$0")/../.."
umask 022
work=$(mktemp -d /tmp/toneferry-signature.XXXXXXXX)
export GNUPGHOME="$work/keys"
mkdir -m 700 "$GNUPGHOME"
cleanup() {
    gpgconf --kill all || :
    rm -rf -- "$work"
}
trap cleanup EXIT
packages=("$bundle"/toneferry-candidate-*.pkg.tar.zst)
[[ ${#packages[@]} == 1 && -f ${packages[0]} ]] || exit 1
pkg=${packages[0]##*/}
(cd "$bundle" && sha256sum "$pkg" install-inventory.json | cmp SHA256SUMS -)
grep -qx 'TONEFERRY_OFFICIAL_PROVIDER:BOOL=ON' "$build/CMakeCache.txt"
mkdir "$work/stage"
bsdtar -xf "$bundle/$pkg" -C "$work/stage"
python3 scripts/check_release_assets.py --build "$build" --stage "$work/stage" \
    --local-codec --provider-pin "$(cat keys/official-plugin.pub)" --inventory "$work/inventory.json"
cmp "$bundle/install-inventory.json" "$work/inventory.json"
python3 -B tests/e2e/arch_sbom.py "$build" "$bundle"
python3 -B scripts/check_ffmpeg_relink.py --build "$build" --stage "$work/stage" \
    --source "$source" --export "$work/relink" > "$work/relink-report.json"
mkdir -m 700 -- "$out"
tar -C "$work" -cf "$out/relink.tar" relink
cp "$bundle/$pkg" "$bundle"/{install-inventory.json,runtime.txt,sbom.cdx.json,dependencies.txt,SHA256SUMS} "$out/"
gpg --batch --pinentry-mode loopback --passphrase '' --quick-generate-key \
    'ToneFerry temporary rehearsal (DO NOT TRUST)' ed25519 sign 1d
fingerprint=$(gpg --batch --with-colons --list-keys | awk -F: '$1=="fpr" {print $10}')
[[ $fingerprint =~ ^[A-F0-9]{40}$ ]]
gpg --batch --export "$fingerprint" > "$out/rehearsal.gpg"
(
    cd "$out"
    sha256sum "$pkg" install-inventory.json runtime.txt sbom.cdx.json dependencies.txt relink.tar > EVIDENCE.sha256
    gpg --batch --local-user "$fingerprint" --detach-sign "$pkg"
    gpg --batch --local-user "$fingerprint" --detach-sign EVIDENCE.sha256
)
echo "TEMPORARY SIGNER ONLY: $fingerprint"
tests/e2e/arch_test_package.sh "$build" "$out" "$fingerprint"
