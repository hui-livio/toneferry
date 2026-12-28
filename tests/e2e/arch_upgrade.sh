#!/usr/bin/env bash
# Offline C2. Use trusted local download sets and a disposable copy of a prepared Arch root.
set -euo pipefail
if [[ $# != 4 || $EUID == 0 ]]; then
    echo "Usage (ordinary user): $0 ARCH_ROOT OLD_DOWNLOAD NEW_DOWNLOAD NEW_EVIDENCE_DIR" >&2
    exit 2
fi
base=$(realpath -e "$1")
old=$(realpath -e "$2")
new=$(realpath -e "$3")
out=$(realpath -m "$4")
cd "$(dirname "$0")/../.."
[[ $base != / && -d $base/var/lib/pacman/local && ! -e $base/usr/bin/toneferry ]]
previous=("$old"/*.pkg.tar.zst)
current=("$new"/*.pkg.tar.zst)
# Pin each archive before verification. The desktop bytes can be shared by distinct packages.
previous_digest=$(sha256sum < "$previous")
current_digest=$(sha256sum < "$current")
for bundle in "$old" "$new"; do
    scripts/prepare_arch_download.sh --release --check "$bundle"
done
version() {
    bsdtar -xOf "$1" .PKGINFO | sed -n 's/^pkgver = //p'
}
[[ $(vercmp "$(version "$current")" "$(version "$previous")") == 1 ]]
mkdir -m 700 -- "$out"
work=$(mktemp -d)
root=$work/root
isolated=(unshare --user --map-root-user --map-auto --net --)
trap '"${isolated[@]}" rm -rf -- "$work"' EXIT
mkdir "$work/cache"
"${isolated[@]}" cp -a --reflink=auto -- "$base" "$root"
# Only these local system packages may be unsigned. No sync repositories are configured.
printf '[options]\nArchitecture = auto\nLocalFileSigLevel = Optional\n' > "$work/pacman.conf"
pm() {
    "${isolated[@]}" pacman --config "$work/pacman.conf" --root "$root" \
        --dbpath "$root/var/lib/pacman" --cachedir "$work/cache" --logfile "$out/pacman.log" --noconfirm "$@"
}
sandbox() {
    bwrap --unshare-all --die-with-parent --new-session --clearenv --ro-bind "$root" / \
        --dev /dev --proc /proc --tmpfs /run --tmpfs /tmp --tmpfs /home --dir /home/tester --tmpfs /mnt \
        --bind "$out" /mnt/evidence --ro-bind tests/e2e/arch_upgrade_profile.py /mnt/probe.py \
        --ro-bind tests/e2e/desktop_open.py /mnt/desktop_open.py --ro-bind tests/e2e/desktop_media.py /mnt/desktop_media.py \
        --ro-bind scripts/with_ci_audio.sh /mnt/audio --ro-bind tools/check_runtime_dependencies.py /mnt/dependencies.py \
        --ro-bind assets/audio/sample.flac /mnt/selected.flac --ro-bind tests/fixtures/keyboard_seek.flac /mnt/seek.flac \
        --setenv HOME /home/tester --setenv PATH /usr/bin --setenv LANG C.UTF-8 --setenv QT_QPA_PLATFORM offscreen \
        --chdir /tmp -- "$@"
}
inventory() {
    python3 - "$root" "$1/install-inventory.json" "$2" <<'PY'
import hashlib
import json
import os
from pathlib import Path
import stat
import sys

root, manifest, state = sys.argv[1:]
data = json.loads(Path(manifest).read_text())
if data["test_signer"] or not data["files"]:
    raise ValueError("Expected an official install inventory")
# The same manifest controls both installation checks and the removal audit.
for program in ("toneferry_desktop", "toneferry_quickjs_startup_worker", "toneferry-db"):
    if f"usr/bin/{program}" not in data["files"]:
        raise ValueError(f"Missing program in install inventory: {program}")
for name, expected in data["files"].items():
    if not name.startswith("usr/") or ".." in Path(name).parts:
        raise ValueError(name)
    path = Path(root) / name
    if state == "removed":
        if os.path.lexists(path):
            raise ValueError(f"Residual path: {name}")
        continue
    if path.is_symlink():
        actual = {"target": os.readlink(path)}
    else:
        with path.open("rb") as stream:
            actual = {"sha256": hashlib.file_digest(stream, "sha256").hexdigest(),
                      "mode": stat.S_IMODE(path.stat().st_mode)}
    if actual != expected:
        raise ValueError(f"Inventory mismatch: {name}")
print(state, len(data["files"]), "paths")
PY
}
pm -Dk
pm -Q > "$out/base.txt"
sandbox bash -ec 'test "$(id -u)" != 0; test -z "$(ls -A "$HOME")"; cat /proc/net/dev'
pin=$(cat keys/official-plugin.pub)
provider=$(bsdtar -xOf "$current" usr/share/toneferry/plugins/local-file/1.1.0/local-provider.zip | sha256sum)
install_version() {
    local pkg=$1 run=$2 v
    v=$(version "$pkg")
    pm -U "$pkg"
    pm -Dk
    pm -Qk toneferry
    [[ $(pm -Q toneferry) == "toneferry $v" ]]
    inventory "$(dirname "$pkg")" installed
    [[ $(sandbox toneferry --version) == "ToneFerry ${v%-*}" ]]
    if [[ $run != fresh ]]; then
        sandbox python3 -B /mnt/probe.py /mnt/evidence/profile "$pin" "${provider%% *}"
    fi
    sandbox dbus-run-session -- /mnt/audio python3 -B /mnt/desktop_open.py /usr/bin/toneferry /mnt/selected.flac --playback
    sandbox dbus-run-session -- /mnt/audio env TONEFERRY_CI_PLAYBACK_LIBRARIES="/mnt/evidence/$run.txt" \
        python3 -B /mnt/desktop_media.py /usr/bin/toneferry /mnt/seek.flac
    sandbox python3 -B /mnt/dependencies.py /usr/bin --local-only --require-phases \
        --playback "/mnt/evidence/$run.txt" > "$out/$run.runtime"
    (cd "$out" && sha256sum "$run".{json,txt,runtime}) >> "$work/evidence.sha256"
}
# First launch the unmodified new package before any old desktop or recovery profile exists.
install_version "$current" fresh
pm -R toneferry
inventory "$new" removed
pm -Q | cmp "$out/base.txt" -
install_version "$previous" baseline
install_version "$current" upgrade
install_version "$previous" rollback
install_version "$current" retry
cmp "$out/baseline.runtime" "$out/rollback.runtime"
cmp "$out/fresh.runtime" "$out/upgrade.runtime"
cmp "$out/upgrade.runtime" "$out/retry.runtime"
pm -R toneferry
inventory "$old" removed
inventory "$new" removed
pm -Dk
pm -Q | cmp "$out/base.txt" -
[[ $(sha256sum < "$previous") == "$previous_digest" && $(sha256sum < "$current") == "$current_digest" ]] || {
    echo 'Package changed during installation checks' >&2
    exit 1
}
(cd "$out" && sha256sum --quiet --strict --check "$work/evidence.sha256")
# Publish only after both removals and a final check of all five sets of samples.
python3 - "$work/evidence.sha256" "${current_digest%% *}" "${previous_digest%% *}" > "$out/.acceptance.tmp" <<'PY'
import json
from pathlib import Path
import sys

manifest, current, previous = sys.argv[1:]
files = {name: digest for digest, name in (line.split() for line in Path(manifest).read_text().splitlines())}
if len(files) != 15:
    raise ValueError("Incomplete installation evidence")
print(json.dumps(dict(package_sha256=current, previous_package_sha256=previous, files=files),
                 sort_keys=True, indent=2))
PY
mv "$out/.acceptance.tmp" "$out/acceptance.json"
echo "Arch upgrade, rollback, retry and removal passed"
