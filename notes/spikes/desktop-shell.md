# U0：桌面依赖探针（2026-12-11）

**结论：可以在现有 Qt Widgets 上推进 U1，不据此接入正式窗口。** [探针](../../tools/spikes/desktop_shell.cpp)在 Arch 用户空间的 Qt 6.12.1 上构建并运行；Fluent 控件和 QWindowKit 共用一个 `QWidget`，没有播放器、数据库或设置写入。以下开发证据不替代 D-002 原生 Arch 目标会话。

## 离线准备（D-035）

2026-12-21 更新：下表保留 U0 独立探针的历史环境。当前离线命令适用于新版 SDK，完整播放器和独立探针均需 Fluent-Qt ≥ 1.13.4。CI 使用 [v1.13.4](https://github.com/calvinhxx/Fluent-Qt/releases/tag/v1.13.4) 的 `fluent-qt-1.13.4-2-x86_64.pkg.tar.zst`，下载地址与 SHA-256 见[安装脚本](../../scripts/install_arch_deps.sh)。

| 依赖 | 实测版本与来源 | 许可 |
|---|---|---|
| Fluent-Qt | [calvinhxx/Fluent-Qt v1.13.1](https://github.com/calvinhxx/Fluent-Qt/releases/tag/v1.13.1)，提交 `03682c2f3afbac93227e194a68881d2cfceef52d`。使用上游发布的 Arch SDK 包 `fluent-qt-1.13.1-2-x86_64.pkg.tar.zst`，不需要 Gallery。 | MIT；内含 Inter 衍生字体（OFL-1.1）及 Fluent UI System Icons（MIT），分发时保留上游 `THIRD_PARTY_NOTICES.md` 与相应许可。 |
| QWindowKit | [stdware/qwindowkit 1.5.0](https://github.com/stdware/qwindowkit/tree/35e88f3655720ed0537c7dd1dde243bf4a70c94c)，提交 `35e88f3655720ed0537c7dd1dde243bf4a70c94c`。[Arch extra 的构建配方](https://gitlab.archlinux.org/archlinux/packaging/packages/qwindowkit/-/blob/1.5.0-1/PKGBUILD)对应 `qwindowkit-1.5.0-1-x86_64.pkg.tar.zst`。 | Apache-2.0。 |

优先使用已安装的 Fluent-Qt ≥ 1.13.4 和 QWindowKit。无管理员权限时，可在联网准备阶段缓存两个包和 Arch 包的 `.sig`；用上游 Release 摘要核对 SDK，用 Arch keyring 核验 QWindowKit 签名。以下在仓库根目录执行，假设包位于 `build/u0-deps/`，系统已提供所需 Qt 6 Widgets／Test、C++23 工具链、CMake 和 Ninja：

```sh
(cd build/u0-deps && set -e
 sha256sum -c <<'SUMS'
110369cf9425bb58da606a140d17c9a318944841c46a19577cc5d995cdf9ef06  fluent-qt-1.13.4-2-x86_64.pkg.tar.zst
e8934c9d509278fac4398ec98e8e1b82f9a85ab5b6b9579c7200d8462bfd5b25  qwindowkit-1.5.0-1-x86_64.pkg.tar.zst
SUMS
 qwk=qwindowkit-1.5.0-1-x86_64.pkg.tar.zst
 pacman-key --verify "$qwk.sig" "$qwk"
 mkdir -p fluent-qt qwindowkit
 bsdtar -xf fluent-qt-1.13.4-2-x86_64.pkg.tar.zst -C fluent-qt
 bsdtar -xf "$qwk" -C qwindowkit)
```

仅显式启用独立工程的探针；若两个包都已安装，省略 `CMAKE_PREFIX_PATH`。普通配置不下载依赖，不新增主工程子模块或安装项。

```sh
cmake -S tools/spikes -B build/u0-desktop -G Ninja -DTONEFERRY_SPIKE_DESKTOP=ON \
  -DCMAKE_PREFIX_PATH="$PWD/build/u0-deps/fluent-qt/usr;$PWD/build/u0-deps/qwindowkit/usr"
cmake --build build/u0-desktop
ctest --test-dir build/u0-desktop -R '^toneferry\.spike\.desktop$' --no-tests=error --output-on-failure
```

## 已观察到什么

- **构建与控件：** Arch x86_64／WSL2，Clang Debug 和 GCC Release 均在禁网命名空间从空目录配置、构建；`toneferry.spike.desktop` 分别连续通过 3 次及通过 1 次。offscreen 用例依次选择浅、深、高对比，核对按钮和滑块的生效主题、按钮渲染变化；按空格切换为 Pause、Tab 到滑块、右方向键前进一步、Shift+Tab 回到播放按钮。
- **合成器交互：** 在独立的 Sway 1.12 无头 Wayland 会话中，将窗口设为浮动且无合成器边框，通过虚拟指针拖动标题栏空白处，再拖右下角。Qt 客户端实际发出了 `xdg_toplevel.move` 和 `resize`。合成器 `get_tree` 返回的 `(x, y, 宽, 高)` 依次是 `(360,260,560,200)` → `(446,307,560,200)` → `(446,307,630,245)`：前一次只移动，后一次只缩放。不是用 `QWidget::move()`／`resize()` 模拟拖动。
- **生产回归：** Clang Debug 全栈配置 `build/s2-qt-output` 的 350 项启用测试通过；`FIRST-01`、`LOCAL-01` 在该配置禁用，本次未跑严格入口。

## 原生 Arch 复验（待 D-002）

1. 在选定的桌面会话启动 `build/u0-desktop/toneferry_desktop_spike`（不加 `--self-test`）。记录桌面／合成器版本、是否浮动、启动输出中的 Qt 和平台名；Wayland 预期为 `wayland`，不能把 `xcb` 或 `offscreen` 当作 Wayland 结果。
2. 切换三种主题，观察标题及播放控件；用 Tab／Shift+Tab 往返，检查焦点环可见。空格切换播放／暂停、方向键改变进度。主题选框和关闭按钮应接收点击而不拖动窗口。
3. 在非最大化的浮动窗口拖标题栏，再拖右下角：前一次位置变化但大小不变，后一次宽高变化但左上角不动。Wayland 可用 `WAYLAND_DEBUG=client` 核对请求，同时观察窗口实际几何变化；单有请求不算通过。记录每项结果及失败的会话。Arch 滚动升级后重新验证包组合：本次两个包的 `.BUILDINFO` 分别记录 Qt 6.12.1（Fluent-Qt）和 6.11.0（QWindowKit），运行时均为 6.12.1。

原生会话未取证前 D-038 保持开放。此次不验证真实播放、主题持久化、正式视觉对比度或 X11 发布支持；若目标会话失败，保留 Qt Widgets 迁移 VM，S4 前复核正式窗口方案，不自动降级。
