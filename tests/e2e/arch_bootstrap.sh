#!/usr/bin/env bash
# Prepare a disposable Arch root from scratch. Network only during synchronization and download.
set -euo pipefail
if [[ $# != 2 || $EUID == 0 ]]; then
    echo "Usage as regular user: $0 DEPENDENCIES.txt NEW_DIRECTORY" >&2
    exit 2
fi
dependencies=$(realpath -e "$1")
mkdir -- "$2"
cd "$2"
umask 022
mkdir -p root/var/lib/pacman cache hooks
mkdir -m 700 keys
# Only the verifier outside the target receives the public keyring and its trust data.
cp /etc/pacman.d/gnupg/{pubring.gpg,trustdb.gpg} keys/
cat >pacman.conf <<CONFIG
[options]
Architecture = auto
SigLevel = Required DatabaseOptional TrustedOnly
LocalFileSigLevel = Required TrustedOnly
ParallelDownloads = 10
NoProgressBar
GPGDir = $PWD/keys
CacheDir = $PWD/cache
LogFile = $PWD/pacman.log
HookDir = $PWD/hooks
CONFIG
for repo in core extra; do
    echo "[$repo]" >>pacman.conf
    for mirror in mirrors.ustc.edu.cn/archlinux mirrors.aliyun.com/archlinux geo.mirror.pkgbuild.com; do
        echo "Server = https://$mirror/$repo/os/\$arch" >>pacman.conf
    done
done
awk 'NF != 2 || $1 !~ /^[a-z0-9][a-z0-9+.@_-]*$/ {exit 1} {print $1}' "$dependencies" >targets
echo base python binutils pipewire wireplumber dbus noto-fonts >>targets
read -ra packages <<< "$(tr '\n' ' ' <targets)"
pm=(unshare -Ur --map-auto pacman --noconfirm --config "$PWD/pacman.conf" --root "$PWD/root" --dbpath "$PWD/root/var/lib/pacman")
"${pm[@]}" -Sy
sha256sum root/var/lib/pacman/sync/*.db >sync.sha256
"${pm[@]}" -Sp --print-format '%l %s %h' "${packages[@]}" >plan
"${pm[@]}" -Sw "${packages[@]}" >download.log 2>&1
unshare -Ur --map-auto --mount --net --pid --fork --mount-proc bash -s >install.log 2>&1 <<'INSTALL'
set -euo pipefail
root=$PWD/root
mkdir -p "$root"/{dev,proc}
mount -t tmpfs -o mode=0755 tmpfs "$root/dev"
for device in null zero random urandom; do
    touch "$root/dev/$device"
    mount --bind "/dev/$device" "$root/dev/$device"
done
mount --bind /proc "$root/proc"
options=(--config "$PWD/pacman.conf" --root "$root" --dbpath "$root/var/lib/pacman" --noconfirm)
read -ra targets <<< "$(tr '\n' ' ' < targets)"
pacman "${options[@]}" -S base
pacman "${options[@]}" -S --needed "${targets[@]}"
pacman "${options[@]}" -Dk
pacman "${options[@]}" -Q >installed.txt
pacman "${options[@]}" -Qk >files.log
chroot "$root" dbus-uuidgen --ensure=/etc/machine-id
chroot "$root" useradd --uid 1000 --user-group -m -s /bin/bash tester
INSTALL
test ! -e root/usr/bin/toneferry
for desc in root/var/lib/pacman/local/*/desc; do
    grep -A1 -x '%VALIDATION%' "$desc" | grep -qx pgp
done
echo "Verified packages: $(wc -l <installed.txt)"
