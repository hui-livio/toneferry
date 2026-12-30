#!/usr/bin/env bash
set -euo pipefail

installer=$(realpath "$(dirname "$0")/../../scripts/install_arch_deps.sh")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export trace=$tmp/trace
unset GITHUB_ACTIONS TONEFERRY_CI_ARCH_UPGRADED
# Keep real package managers, Git and network tools out of PATH, even in root CI.
for cmd in bash dirname mktemp rm sha256sum; do
    ln -s "$(command -v "$cmd")" "$tmp/$cmd"
done
cat >"$tmp/mock" <<'MOCK'
#!/bin/bash
case ${0##*/} in
    sudo) exec "$@" ;;
    vcpkg) echo "vcpkg $*" >>"$trace" ;;
    git) echo "git $*" >>"$trace" ;;
    python3) [[ $* == "-m venv $RUNNER_TEMP/cmake-tools" ]] ;;
    pip) echo "pip $*" >>"$trace" ;;
    pacman)
        echo "$*" >>"$trace"
        case $1 in
            -Syu|-S) exit "${install_status:-0}" ;;
            -T)
                [[ -e $trace.installed ]] && exit 0
                [[ $2 == quickjs-ng=* ]] && exit "${qjs_status:-0}"
                exit "${query_status:-0}" ;;
            -U) [[ -s ${!#} ]] || exit 98; : > "$trace.installed" ;;
            *) exit 99 ;;
        esac ;;
    sha256sum)
        read -r digest package
        [[ $1 == --check && -s $package ]] || exit 97
        if [[ $package == */quickjs-ng-* ]]; then
            [[ $digest == d7cbafd0556058a04b644dd5977ae3a6ba21831b4060764ad4d3a0f60fa37a3e ]] || exit 97
        else
            [[ $digest == a16834c55e981c1652a35a7047b991c6e4a212a9649d7b256ee47bb503e607ba ]] || exit 97
        fi
        echo "verified $package" >>"$trace" ;;
    curl) echo "curl $*" >>"$trace"; printf invalid >"${!#}" ;;
esac
MOCK
chmod +x "$tmp/mock"
for cmd in sudo git pacman curl vcpkg; do ln -s mock "$tmp/$cmd"; done

run() {
    local expected=$1 status=0
    shift
    : >"$trace"
    rm -f "$trace.installed"
    PATH=$tmp "$installer" "$@" || status=$?
    [[ $status == "$expected" ]]
}

run 2 --invalid
[[ ! -s $trace ]]
run 0
grep -q '^-Syu --needed base-devel .* quickjs-ng ' "$trace"
for package in dbus noto-fonts noto-fonts-cjk; do
    grep -Eq "^-Syu .* $package( |$)" "$trace"
done
grep -qx 'vcpkg install --triplet x64-linux' "$trace"
install_status=42 run 42
[[ $(wc -l <"$trace") == 1 ]]
run 0 --noconfirm --fluent
grep -q '^-Syu --needed --noconfirm ' "$trace"
[[ $(tail -1 "$trace") == '-T fluent-qt>=1.13.5' ]]
query_status=1 run 1 --fluent
[[ $(tail -1 "$trace") == '-T fluent-qt>=1.13.5' ]]
query_status=127 run 1 --fluent
grep -Fq 'releases/download/v1.13.5/fluent-qt-1.13.5-2-x86_64.pkg.tar.zst' "$trace"
TONEFERRY_CI_ARCH_UPGRADED=1 run 0 --noconfirm --fluent
grep -q '^-Syu --needed --noconfirm ' "$trace"
GITHUB_ACTIONS=true run 0 --noconfirm --fluent
grep -q '^-Syu --needed --noconfirm ' "$trace"
GITHUB_ACTIONS=true TONEFERRY_CI_ARCH_UPGRADED=1 run 0 --noconfirm --fluent
grep -q '^-S --needed --noconfirm base-devel .* quickjs-ng ' "$trace"
[[ $(tail -1 "$trace") == '-T fluent-qt=1.13.5-2' ]]

# Only the success case substitutes the verifier; the corrupt archive above uses real SHA-256.
ln -sf mock "$tmp/sha256sum"
GITHUB_ACTIONS=true query_status=127 run 0 --noconfirm --fluent
package=$(sed -n 's/^verified //p' "$trace")
[[ $package == */fluent-qt-1.13.5-2-x86_64.pkg.tar.zst ]]
grep -Fxq -- "-U --needed --noconfirm $package" "$trace"
[[ $(tail -1 "$trace") == '-T fluent-qt=1.13.5-2' ]]
[[ ! -e $(dirname "$package") ]]

# Exercise the workflow entry point with no real package or Python installations.
export RUNNER_TEMP="$tmp" GITHUB_PATH="$tmp/github-path" GITHUB_ACTIONS=true
mkdir -p "$tmp/cmake-tools/bin"
ln -s mock "$tmp/python3"
ln -s "$tmp/mock" "$tmp/cmake-tools/bin/pip"
setup="$(dirname "$installer")/ci_arch.sh"
for profile in base full-desktop; do
    : >"$trace"
    : >"$GITHUB_PATH"
    PATH="$tmp" "$setup" "$profile"
    [[ $(grep -c '^-S ' "$trace") == 1 ]]
    grep -qx 'pip install --only-binary=:all: cmake==4.5.1' "$trace"
    grep -Fxq "$tmp/cmake-tools/bin" "$GITHUB_PATH"
    if [[ $profile == base ]]; then
        grep -q '^-S --needed --noconfirm ninja clang ' "$trace"
        if grep -q 'qt6-base' "$trace"; then exit 1; fi
    else
        grep -q '^-S --needed --noconfirm base-devel .* qt6-base ' "$trace"
        grep -qx -- '-T fluent-qt=1.13.5-2' "$trace"
    fi
done

# Simulate a rolling mirror with newer QuickJS and a matching Fluent SDK.
rm -f "$trace.installed"
: >"$trace"
qjs_status=127 PATH="$tmp" "$setup" full-desktop
package="$tmp/quickjs-ng-0.18.0-1-x86_64.pkg.tar.zst"
grep -Fxq "verified $package" "$trace"
grep -Fxq -- "-U --needed --noconfirm $package" "$trace"
[[ $(grep -Fxc -- '-T quickjs-ng=0.18.0-1' "$trace") == 2 ]]
