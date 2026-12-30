#!/usr/bin/env bash
# Probe the same sandbox launcher with a tiny temporary checkout, before building.
set -euo pipefail
root=${1:?Expected a prepared Arch userspace}
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/scripts"
cp "$(dirname "$0")/../../scripts/ci_offline_sandbox.sh" "$tmp/scripts/"
readlink /proc/self/ns/net >"$tmp/host-net"
cat >"$tmp/scripts/ci_offline.sh" <<'PROBE'
#!/usr/bin/env bash
set -euo pipefail
[[ -z ${HOST_ONLY:-} && ! -S /var/run/docker.sock ]]
[[ ! -w scripts/ci_offline.sh && -w build/ci-offline ]]
prefix=vcpkg_installed/x64-linux
[[ ! -w $prefix && -f $prefix/include/iguana/json_reader.hpp && -f $prefix/include/ormpp/query.hpp ]]
[[ -f $prefix/include/frozen/string.h ]]
for name in iguana ormpp frozen; do
    [[ -s $prefix/share/$name/copyright && -s $prefix/share/$name/vcpkg.spdx.json ]]
done
outer=$(readlink /proc/self/ns/net)
inner=$(unshare --user --map-root-user --net -- readlink /proc/self/ns/net)
[[ "$outer" != "$(cat host-net)" && "$inner" != "$outer" ]]
[[ $(awk -F: 'NR > 2 && $1 !~ /^[ ]*lo$/ { count++ } END { print count+0 }' /proc/net/dev) == 0 ]]
echo isolated >build/ci-offline/result
echo summary >>"$GITHUB_STEP_SUMMARY"
exit 42
PROBE
chmod +x "$tmp/scripts/ci_offline.sh"
touch "$tmp/summary"
status=0
HOST_ONLY=private GITHUB_STEP_SUMMARY="$tmp/summary" "$tmp/scripts/ci_offline_sandbox.sh" "$root" || status=$?
[[ $status == 42 && $(cat "$tmp/build/ci-offline/result") == isolated && $(cat "$tmp/summary") == summary ]]
