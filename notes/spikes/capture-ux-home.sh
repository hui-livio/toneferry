#!/bin/sh
# Capture only the initial Qt backing store, using a fresh local profile.
set -eu
app=$(realpath "${1:?pass the path to toneferry_desktop}")
test -f "$app" && test -x "$app" || exit 1
mkdir -p build
profile=$(mktemp -d "$PWD/build/ux-home.XXXXXXXX")
cd "$profile"
printf 'Capture directory: %s\n' "$profile"
sha256sum "$app" > binary.sha256
status=0
set --
if [ -n "${TONEFERRY_TEST_PIPEWIRE_SOCKET:-}" ]; then
    test -S "$TONEFERRY_TEST_PIPEWIRE_SOCKET" || exit 2
    set -- "PIPEWIRE_REMOTE=$TONEFERRY_TEST_PIPEWIRE_SOCKET"
fi
env -i "$@" PATH="$PATH" HOME="$PWD" XDG_RUNTIME_DIR="$PWD" LANG=C.UTF-8 \
    QT_QPA_PLATFORM=minimal QT_DEBUG_BACKINGSTORE=1 QT_SCALE_FACTOR=1 \
    dbus-run-session -- timeout -k 2 3 "$app" > launch.log 2>&1 || status=$?
if [ "$status" -ne 124 ]; then
    echo "Unexpected exit $status. Check launch.log" >&2
    exit 1
fi
python3 - <<'PY'
import pathlib
import struct

for path in reversed(sorted(pathlib.Path.cwd().glob("output*.png"))):
    data = path.read_bytes()
    if data.startswith(b"\x89PNG\r\n\x1a\n") and data.endswith(b"IEND\xaeB`\x82"):
        print(path, struct.unpack(">II", data[16:24]))
        break
else:
    raise SystemExit("No complete frame found. Check launch.log and Qt minimal plugin.")
PY
