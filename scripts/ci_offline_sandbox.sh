#!/usr/bin/env bash
# Mount the prepared Arch userspace without the Docker daemon, host home or network.
set -euo pipefail
cd "$(dirname "$0")/.."
root=${1:?Expected a prepared Arch userspace}
build="$PWD/build/ci-offline"
# The source bind is read-only. Create the nested mount point before entering isolation.
mkdir -p "$build" "$PWD/vcpkg_installed"
args=(
    --unshare-all --die-with-parent --new-session --clearenv
    --ro-bind "$root/usr" /usr --ro-bind "$root/etc" /etc --ro-bind "$root/opt" /opt
    --symlink usr/bin /bin --symlink usr/bin /sbin --symlink usr/lib /lib --symlink usr/lib /lib64
    --dev /dev --proc /proc --tmpfs /tmp --tmpfs /run --dir /var/tmp --dir /tmp/home
    --ro-bind "$PWD" "$PWD" --bind "$build" "$build" --chdir "$PWD"
    --ro-bind "$root/opt/vcpkg_installed" "$PWD/vcpkg_installed"
    --setenv PATH /opt/cmake-tools/bin:/usr/bin --setenv LANG C.UTF-8 --setenv HOME /tmp/home
)
if [[ -n ${GITHUB_STEP_SUMMARY:-} ]]; then
    args+=(--bind "$GITHUB_STEP_SUMMARY" /tmp/summary --setenv GITHUB_STEP_SUMMARY /tmp/summary)
fi
for name in GITHUB_SHA GITHUB_RUN_ID GITHUB_RUN_ATTEMPT; do
    args+=(--setenv "$name" "${!name:-}")
done
exec bwrap "${args[@]}" -- ./scripts/ci_offline.sh
