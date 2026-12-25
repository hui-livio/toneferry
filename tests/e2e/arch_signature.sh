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
scripts/prepare_arch_download.sh "$build" "$bundle" "$source" "$out"
packages=("$out"/toneferry-candidate-*.pkg.tar.zst)
pkg=${packages[0]##*/}
python3 -B tests/e2e/arch_sbom.py "$build" "$out"
# Preserve the rehearsal verifier's two original manifest names and formats.
mv "$out/SHA256SUMS" "$out/EVIDENCE.sha256"
cp "$bundle/SHA256SUMS" "$out/"
gpg --batch --pinentry-mode loopback --passphrase '' --quick-generate-key \
    'ToneFerry temporary rehearsal (DO NOT TRUST)' ed25519 sign 1d
fingerprint=$(gpg --batch --with-colons --list-keys | awk -F: '$1=="fpr" {print $10}')
[[ $fingerprint =~ ^[A-F0-9]{40}$ ]]
gpg --batch --export "$fingerprint" > "$out/rehearsal.gpg"
(
    cd "$out"
    gpg --batch --local-user "$fingerprint" --detach-sign "$pkg"
    gpg --batch --local-user "$fingerprint" --detach-sign EVIDENCE.sha256
)
echo "TEMPORARY SIGNER ONLY: $fingerprint"
tests/e2e/arch_test_package.sh "$build" "$out" "$fingerprint"
