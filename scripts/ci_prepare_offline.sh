#!/usr/bin/env bash
# Run on the disposable Ubuntu VM. Docker supplies packages, never the test runtime.
set -euo pipefail
cd "$(dirname "$0")/.."
root="${RUNNER_TEMP:?}/offline-arch"
mkdir "$root"

# Check the nested namespace operation before downloading the Arch image.
bwrap --unshare-all --die-with-parent --ro-bind / / --proc /proc --dev /dev \
    -- /usr/bin/unshare --user --map-root-user --net -- /usr/bin/true || {
    echo '::error::The VM cannot create nested offline namespaces. See docs/07 for native Arch acceptance.'
    exit 1
}

# Export only the installed userspace. The checkout and package database stay out
# of the archive. Keep all installer output off the tar stream.
docker run --rm --mount "type=bind,source=$PWD,target=/checkout,readonly" \
    --workdir /work --env "RUNNER_UID=$(id -u)" --env GITHUB_ACTIONS=true --env GITHUB_PATH=/tmp/github-path \
    --env RUNNER_TEMP=/opt archlinux:base-devel bash -euo pipefail -c '
    {
        pacman-key --init
        pacman -Syu --needed --noconfirm git python pipewire wireplumber nasm
        cp -R /checkout/. /work/
        ./scripts/ci_arch.sh full-desktop
        export PATH="/opt/cmake-tools/bin:$PATH"
        bash scripts/ci_vcpkg.sh /tmp/vcpkg
        mkdir -p /opt/vcpkg_installed
        cp -a vcpkg_installed/x64-linux /opt/vcpkg_installed/
        curl --fail --location --retry 3 https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz -o /tmp/ffmpeg.tar.xz
        ./scripts/build_local_ffmpeg.sh /tmp/ffmpeg.tar.xz /opt/local-ffmpeg
        dbus-uuidgen >/etc/machine-id
        if ! getent passwd "$RUNNER_UID" >/dev/null; then
            useradd -M -d /tmp/home -u "$RUNNER_UID" ci-runner
        fi
    } >&2
    exec tar -C / -cf - usr etc opt
' | tar --no-same-owner --no-same-permissions -xf - -C "$root"
