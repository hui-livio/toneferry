#!/usr/bin/env bash
# en: Run from the repository root on an XCB desktop with a private accessibility bus.
# zh_CN: 在 XCB 桌面从仓库根目录运行，使用独立无障碍总线。
set -euo pipefail
export TONEFERRY_TEST_ATSPI_PROBE
TONEFERRY_TEST_ATSPI_PROBE=$(realpath -e "${1:?Pass the compiled check_search_atspi probe}")
runtime=$(mktemp -d)
cleanup() {
    # en: Wait for the document portal to unmount before removing the private runtime.
    # zh_CN: 等待文档门户卸载后再清理私有运行目录。
    for _ in {1..50}; do
        if ! mountpoint -q "$runtime/doc"; then
            rm -r --one-file-system -- "$runtime"
            return
        fi
        sleep .1
    done
    echo "Portal still mounted, retained $runtime" >&2
}
trap cleanup EXIT
unset AT_SPI_BUS_ADDRESS
export XDG_RUNTIME_DIR="$runtime" ATSPI_DBUS_IMPLEMENTATION=dbus-daemon
export QT_QPA_PLATFORM=xcb QT_STYLE_OVERRIDE=Fusion QT_LINUX_ACCESSIBILITY_ALWAYS_ON=1
timeout 60 dbus-run-session -- bash -s -- "${2:-build/release/toneferry_desktop_local_playback_tests}" <<'SESSION'
set -euo pipefail
# en: Start the registry before Qt registers the application on this short-lived bus.
# zh_CN: 在 Qt 向临时总线注册应用前先启动无障碍注册服务。
address=$(gdbus call --session --dest org.a11y.Bus --object-path /org/a11y/bus --method org.a11y.Bus.GetAddress)
export AT_SPI_BUS_ADDRESS
AT_SPI_BUS_ADDRESS=$(cut -d "'" -f2 <<<"$address")
gdbus call --address "$AT_SPI_BUS_ADDRESS" --dest org.a11y.atspi.Registry \
    --object-path /org/a11y/atspi/accessible/root --method org.freedesktop.DBus.Peer.Ping >/dev/null
exec "$1" 'desktop recent plays expose*'
SESSION
