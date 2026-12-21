# Arch 音频依赖复验（TF-P003，2026-12-21）

**D-032 仍阻塞发布。** 在 Arch 的 qt6-multimedia 6.12.1-1 上，仅枚举输出设备就足以引入 Qt Network。先验证独立输出适配能否从桌面完整依赖树移除这条路径，再确定 T10 后端。保留当前[发布门禁](../../docs/14-版本发布与兼容性设计.md#5-发布门禁)。

## 复验

在目标会话中安装 C++23 编译器、Qt 6 Multimedia 开发文件、pkg-config、binutils 和 glibc 工具。只传入可信的本地构建，ldd 会调用加载器。

```sh
pacman -Q qt6-multimedia
sha256sum build/release/toneferry_desktop
bash scripts/probe_arch_audio.sh build/release/toneferry_desktop
```

[探针](../../scripts/probe_arch_audio.sh)分别对传入的桌面程序和临时编译的最小程序检查 ELF 直接依赖及 ldd 解析结果，再检查各自实际解析到的 Qt Multimedia 库。只有最小程序会进入设备枚举，限时 10 秒。退出 0 仅表示采集成功。任一目标出现 `Qt Network PRESENT` 即说明该目标在加载时已引入 Qt Network。即使 ldd 未检出，正式包仍须复核运行期插件和动态加载。

## 结果和边界

在工作树基线 `7f05881` 使用主树已有 Release 文件，SHA-256 为 `49217fc4464f4f086239149692e64fb3900a47af03f61ba783a63c06c981bfab`。这是文件复验，未重新构建或确认该文件的源码提交。

| 输入 | 直接依赖（仅列两项 Qt 库） | ldd 解析 |
|---|---|---|
| toneferry_desktop | Qt6Multimedia | Qt6Multimedia、Qt6Network |
| QCoreApplication + QMediaDevices::audioOutputs，启用 --as-needed | Qt6Multimedia | Qt6Multimedia、Qt6Network |

两者的 `/usr/lib/libQt6Multimedia.so.6` 均直接需要 `libQt6Network.so.6`。当前 [Arch 输出目标](../../src/platform/arch/CMakeLists.txt)私有链接 Qt6::Multimedia，[输出实现](../../src/platform/arch/src/qt_audio_output.cpp)使用 QAudioSink。仅收紧链接可见性或加 --as-needed 无法解除上述传递依赖。后续探针应同时验证替代目标和完整桌面，避免遗漏其他链接路径。

**D-002 待原生实测。** 当前内核 6.18.58.1-microsoft-standard-WSL2，XDG_SESSION_TYPE 未设置，/dev/snd 仅有 timer。枚举得到 1 个输出，伴随 VDPAU 缺少 libvdpau_nvidia.so 的警告。未启动播放，未证明真实设备可用。移交原生 Arch 后需按 LINUX-01 记录桌面、显示和音频会话，复验默认设备重建、固定耳机断开暂停且不外放、重连及媒体键。
