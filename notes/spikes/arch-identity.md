# TF-P003 首轮平台交接

2026-12-16，基线 `453ec7f`。按 [D-009／D-028 与 D-002](../../docs/10-设计决策与缺口清单.md) 和 [03 应用身份](../../docs/03-开发设计文档.md#应用身份和-d-bus) 复核。**T08 可开始接入，T10 固定设备仍缺原生证据。** 首轮记录开发探针与接口建议，后续 S4-01 补验见下。

## 给 T08 和 T13 的交接

|对象|现状与动作|
|---|---|
|应用 ID|已确认 `io.github.hui_livio.ToneFerry`。保留 Qt 应用名 `ToneFerry`。桌面入口装至 `/usr/share/applications/<ID>.desktop`，图标为 `/usr/share/icons/hicolor/{scalable,16x16,32x32,48x48,64x64,128x128,256x256}/apps/<ID>`，分别使用 SVG 和 PNG。|
|启动命令|03 模板要求 `Exec=toneferry %U` 和 `TryExec=toneferry`。[当前构建](../../src/ui/desktop/CMakeLists.txt) 安装 `toneferry_desktop` 与同目录 `toneferry_quickjs_startup_worker`。S4-01 已添加同目录的相对链接 `toneferry → toneferry_desktop`，保留原命令。Desktop Entry 发布和多文件 URI 处理仍待接入。建议包名 `toneferry`，待定。|
|资源|正式本地源放在 `/usr/share/toneferry/plugins/local-file/<version>/`，许可在 `/usr/share/licenses/<package>/LICENSE`。[现入口](../../src/ui/desktop/app/local_playback_main.cpp) 仍读内嵌资源，交给 T12/T13。|
|XDG|[12 数据目录](../../docs/12-数据访问与持久化详细设计.md) 及 03 约定配置、数据、缓存、状态、运行时根均加小写 `toneferry/`。数据继续用 `GenericDataLocation/toneferry`，保留同目录下的 `toneferry.db` 和 `instance.lock`。若改用带组织名或应用名的路径会分裂配置和实例锁。仅验证了数据根解析，其他目录仍需逐项接入。|

建议由主控维护一份身份定义，供 Qt、安装模板和服务共用。应用总线名为 `io.github.hui_livio.ToneFerry.Application`，对象路径将 ID 按点拆成段，取 `/io/github/hui_livio/ToneFerry/Application`。MPRIS 的规范化建议保留此 ID 原大小写及下划线，服务名为 `org.mpris.MediaPlayer2.io.github.hui_livio.ToneFerry`，对象路径固定为 `/org/mpris/MediaPlayer2`。两项注册独立处理。下方验证 Qt 接受这些名称，具体派生规则待主控冻结。

## S4-01 安装命令复验（2026-12-16）

在 `c37221d` 上补齐启动命令。Debug 全栈未配置签名桌面包。新断言在旧规则下报告暂存目录缺少 `toneferry`；修复后运行以下检查，6 项通过。

```sh
cmake --preset debug
cmake --build build/debug --target toneferry_tests -j2
ctest --test-dir build/debug --no-tests=error --output-on-failure \
  -R '^toneferry\.(desktop\.installed_runtime|local_media\.installed_.*|architecture\.module_layout|architecture\.playback_comments)$'
```

[暂存脚本](../../tests/e2e/installed_desktop_smoke.sh) 核对两条命令、相对链接和同目录 Worker。[安装用例](../../tests/component/desktop_local_playback.cpp) 通过新命令启动，未签名时预期 `Forbidden`，随后独立用测试签名源和暂存 Worker 播放提取出的样例。另在 `DESTDIR` 下向带空格的前缀重复安装两次，移走整个 bin 目录后从 PATH 启动两条命令，均报告预期的未签名结果。未验证正式签名、URI 或二次启动转发。重跑下方 D-002 探针仍无输出设备。

## 单实例开发与验收边界

[锁实现](../../src/platform/arch/src/instance_lock.cpp) 已在创建播放会话前取得独占锁。[现有用例](../../tests/component/instance_lock.cpp) 覆盖占用、释放后 inode 不变和 exec 释放。入口遇锁失败仍直接退出，未解析 URI 或实现跨进程转发。建议首包新增独立进程测试，按下表验收。

|触发和动作|预期|
|---|---|
|持锁启动，禁用总线或预占服务名|本地 UI 与播放仍可用，报告转发不可用。|
|同一数据目录再次启动，传入 A、B、A 三个本地 URI，再单独打开 A|仅向经 `GetState` 摘要匹配的唯一所有者转发一次，先 A、B 再 A。无参数走 Activate。第二进程不创建数据库、插件或音频对象。|
|持锁但服务未就绪、profile 不匹配、所有者退出或主实例正在关闭|有限等待后明确失败，关闭时返回 Busy，禁止重复提交。日志不包含路径。|
|非法 URI、未知选项或生产版 `--new-instance`|初始化持久化前拒绝，原数据库和队列保持不变。|

## 可复现探针

在仓库根目录用 Bash 运行。临时目录内校验设计模板；每轮启用独立会话总线，验证应用服务独占、唯一所有者、对象路径和 MPRIS 名称。仅枚举音频输出，不创建播放流，不修改宿主路由。模板校验不能证明可执行文件已安装。

```bash
set -eu
probe=$(mktemp -d)
trap 'rm -rf -- "$probe"' EXIT
sed -n '/^\[Desktop Entry\]/,/^Keywords=/p' docs/03-开发设计文档.md |
  sed 's/<app-id>/io.github.hui_livio.ToneFerry/g' > "$probe/io.github.hui_livio.ToneFerry.desktop"
desktop-file-validate "$probe"/*.desktop
cat > "$probe/probe.cpp" <<'CPP'
#include <QCoreApplication>
#include <QAudioDevice>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QMediaDevices>
#include <QStandardPaths>
#include <iostream>

int main(int argc, char** argv)
{
    QCoreApplication app{argc, argv};
    QCoreApplication::setApplicationName("ToneFerry");
    const auto data{QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)};
    if (data != qEnvironmentVariable("EXPECTED_ROOT"))
        return 1;
    std::cout << "xdg=ok\n";
    auto owner{QDBusConnection::sessionBus()};
    auto second{QDBusConnection::connectToBus(QDBusConnection::SessionBus, "second")};
    const QString service{"io.github.hui_livio.ToneFerry.Application"};
    QObject object;
    if (!owner.registerService(service) || !second.isConnected() || second.registerService(service) ||
        second.interface()->serviceOwner(service).value() != owner.baseService())
        return 2;
    if (!owner.registerObject("/io/github/hui_livio/ToneFerry/Application", &object) ||
        !owner.registerService("org.mpris.MediaPlayer2.io.github.hui_livio.ToneFerry"))
        return 3;
    std::cout << "dbus=ok outputs=" << QMediaDevices::audioOutputs().size()
              << " hasDefault=" << !QMediaDevices::defaultAudioOutput().isNull() << '\n';
}
CPP
c++ -std=c++23 "$probe/probe.cpp" -o "$probe/probe" $(pkg-config --cflags --libs Qt6Multimedia Qt6DBus)
export QT_AUDIO_BACKEND=pipewire PULSE_SERVER=unix:/dev/null
XDG_DATA_HOME="$probe/data" EXPECTED_ROOT="$probe/data" timeout 10 dbus-run-session -- "$probe/probe"
env -u XDG_DATA_HOME EXPECTED_ROOT="$HOME/.local/share" timeout 10 dbus-run-session -- "$probe/probe"
XDG_DATA_HOME=relative EXPECTED_ROOT="$HOME/.local/share" timeout 10 dbus-run-session -- "$probe/probe"
timeout 4 pw-dump | python3 -c 'import json,sys; print("sinks",sum(e.get("info",{}).get("props",{}).get("media.class")=="Audio/Sink" for e in json.load(sys.stdin)))'
```

Arch 用户空间、WSL2、Qt DBus/Multimedia 6.12.1、libpipewire 1.6.12。模板校验退出码 0，三轮均返回 `xdg=ok`、`dbus=ok outputs=0 hasDefault=0`。显式绝对数据根得到原路径，未设置和相对路径都回落至 `$HOME/.local/share`。Qt 初始化另报告缺失 VDPAU NVIDIA 库。该探针未调用实际播放器的转发方法。

## D-002 仍待原生 Arch 取证

当前会话的 PipeWire 可连接，首次枚举无 Audio/Sink。即使后续有虚拟输出，也不能证明实体耳机的身份与掉线行为。[Qt 后端](../../src/platform/arch/src/qt_audio_output.cpp) 枚举输出并监测默认设备变化，Fixed 分支明确返回 `audio.fixed_route_unsupported`。T10 前在原生会话记录以下结果。

1. 选择默认输出播放，切换系统默认设备，核对原播放意图和新路由。
2. 对实体耳机重复插拔并重启会话，比对设备标识能否稳定区分设备，验证默认设备切换不会带走固定流。
3. 固定耳机播放时拔出，确认暂停、扬声器无声，重连后仅由用户明确操作恢复。记录真实出声和掉线结果。若后端无法保证该行为，保留阻塞并重估。
