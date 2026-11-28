# Arch 桌面集成与安装包设计

**版本：** V1.4 Arch Linux 基线补充  
**模块顺序：** 08 号模块  
**依赖：** 03、04、07、09、14、18、23  
**目标：** 冻结 Arch 组合根、MPRIS、Desktop Entry、单实例、命令行入口、XDG 目录和 PKGBUILD 安装布局。

## 1. 设计范围

本模块覆盖 `platform/arch`、桌面组合根、用户会话 D-Bus、MPRIS、单实例转发、文件打开入口、图标安装和 Arch 软件包。应用菜单使用 Qt Widgets 自身的菜单和 Action，不实现 D-Bus 菜单。

Domain、Application Service 和 Core 不依赖 D-Bus、Qt Widgets、Desktop Entry、XDG 路径和 Arch 软件包工具。平台适配器把桌面命令转换成 23 规定的 UI 或 Application Command。D-Bus 只承担 MPRIS 和单实例服务。

## 2. 冻结决策

| 主题 | 决策 |
|---|---|
| 组合根 | `platform/arch` 创建 Core、Application、AudioRuntime、UI、MPRIS 和单实例服务 |
| MPRIS | 使用用户会话 D-Bus，状态来自 PlaybackSnapshot，命令进入 PlayerService |
| 单实例 | 使用用户会话 D-Bus 的应用服务名和 OpenFiles/Activate 方法转发第二次启动 |
| 应用菜单 | 使用 Qt Widgets 菜单和 Action，不实现 `org.gtk.Menus`、`org.gtk.Actions` 或其他 D-Bus 菜单协议 |
| 文件入口 | Desktop Entry 使用 `%U` 接收 URI，平台层转为一次性 OpenFilesCommand |
| 目录 | 配置、数据、缓存、状态和运行时路径遵循 XDG 目录 |
| 安装 | 首版提供 Arch PKGBUILD，安装入口、Desktop Entry、图标、本地插件和许可证 |
| MPRIS 故障 | D-Bus 不可用时继续运行本地 UI 和播放，并将 MPRIS 标记为不可用 |
| 崩溃恢复 | 非正常退出后下次启动保持暂停，先完成最小诊断，再等待用户继续 |
| 图标 | 使用纯图形 SVG 和多尺寸 PNG，不在运行时生成品牌图标 |

## 3. Arch 组合根

```text
main()
  → ParseCommandLine
  → AcquireApplicationBusName
  → CreateDatabaseService
  → CreateCredentialStoreAdapter
  → CreateNetworkService/libhv
  → CreatePluginManager/QuickJS
  → CreateAudioRuntime/QtAudioOutput
  → Create Application Services
  → Create MPRIS Adapter
  → Create Qt Presenter/UI
  → Open pending files and show window
```

组合根负责对象创建、依赖注入和关闭顺序。平台对象不能向 Domain 泄漏 Qt、D-Bus 或文件系统类型。

关闭顺序如下：

1. 停止接受新的桌面命令。
2. 通知 UI 和 MPRIS 进入关闭状态。
3. 保存队列、当前位置、音量和设置。
4. 停止 AudioRuntime 和输出设备。
5. 停止 PluginManager、NetworkService 和 AccountService 的后台操作。
6. 完成 DatabaseService 当前事务和 WAL checkpoint。
7. 释放 D-Bus 对象并退出进程。

## 4. 应用身份和 D-Bus

应用身份由 99 决策清单中的 D-009 冻结。所有以下名称从同一身份派生：

- Desktop Entry 文件名
- MPRIS 服务名
- 单实例应用服务名
- 图标名称
- XDG 配置和数据目录
- PKGBUILD 安装包名称

在身份确定前，设计文档使用 `<app-id>` 和 `<app-name>` 占位符。实现中禁止多个模块自行拼接不同名称。

应用菜单、快捷键和设置入口由 Qt Widgets UI 提供。它们不通过 D-Bus 导出，也不依赖桌面环境的 D-Bus 菜单支持。

## 5. 单实例和命令转发

### 5.1 服务方法

```text
<app-id>.Application
  /<app-id>/Application

Methods
  Activate()
  OpenFiles(uris: as)
  ForwardCommand(command: a{sv})
  GetState() → a{sv}
```

服务只运行在当前用户会话总线上。方法参数经过大小和 URI 数量限制。第二次启动不创建 Core、数据库、插件和音频对象。

### 5.2 启动流程

```text
解析命令行和 URI
  → 尝试获取应用服务名
  → 成功：创建主实例并继续启动
  → 失败：调用已有实例的 OpenFiles/Activate
  → 转发成功后退出第二进程
  → 转发失败时报告启动错误并退出
```

主实例收到 OpenFiles 后把 URI 放入 Application Service。文件路径和 URI 只在用户明确打开期间使用，不写入日志和普通错误文本。

### 5.3 并发和重复打开

多个 OpenFiles 请求按接收顺序排队。相同 URI 在同一批次内去重，用户明确再次打开时可以创建新的队列项。正在关闭的主实例拒绝新请求并返回 Busy。

## 6. MPRIS 适配器

### 6.1 对象和接口

```text
Service: org.mpris.MediaPlayer2.<normalized-app-id>
Object:  /org/mpris/MediaPlayer2

Interfaces
  org.mpris.MediaPlayer2
  org.mpris.MediaPlayer2.Player
```

服务名、DesktopEntry 和 Identity 使用 D-009 最终值。对象路径固定为 `/org/mpris/MediaPlayer2`。

### 6.2 基础接口

| 属性或方法 | 来源或行为 |
|---|---|
| `Identity` | 产品显示名 |
| `DesktopEntry` | Desktop Entry 的基础名称 |
| `SupportedUriSchemes` | 首版支持的文件 URI scheme |
| `SupportedMimeTypes` | 首版支持的音频 MIME 类型 |
| `CanRaise` | true，映射到窗口激活 |
| `Raise()` | 激活主窗口 |
| `Quit()` | 提交退出命令，受用户关闭策略控制 |
| `HasTrackList` | 首版为 false |

### 6.3 Player 接口

| 属性或方法 | 映射 |
|---|---|
| `PlaybackStatus` | Playing、Paused、Stopped |
| `LoopStatus` | None、Track、Playlist |
| `Shuffle` | QueueSnapshot.shuffle |
| `Metadata` | TrackId、标题、艺人、专辑、时长和封面引用 |
| `Volume` | PlaybackSnapshot.volume，范围 0 到 1 |
| `Position` | AudioClock 的 positionMs，单位微秒转换 |
| `CanGoNext` | 队列存在可选下一项 |
| `CanGoPrevious` | 队列存在可选上一项 |
| `CanPlay` | 当前项或可播放队列项存在 |
| `CanPause` | 当前输出允许暂停 |
| `CanSeek` | PlaybackSnapshot.canSeek |
| `CanControl` | Application Service 可用 |
| `Play()` | PlayerCommand::Resume 或当前项播放 |
| `Pause()` | PlayerCommand::Pause |
| `PlayPause()` | 按当前状态提交 Play 或 Pause |
| `Stop()` | PlayerCommand::Stop |
| `Next()` | PlayerCommand::Next |
| `Previous()` | PlayerCommand::Previous |
| `Seek(offset)` | 相对当前位置提交 SeekCommand |
| `SetPosition(trackId, position)` | TrackId 不匹配时忽略，匹配时提交绝对 seek |
| `OpenUri(uri)` | 仅对允许的本地音频 URI 转为 OpenFilesCommand |

所有命令都经过 Core 的 operation、generation、revision 和错误规则。MPRIS 不直接调用 AudioRuntime。

### 6.4 PropertiesChanged

PlaybackSnapshot、QueueSnapshot 和设备状态变化后，MPRIS 适配器发布对应属性变化。位置更新按 10 至 20 Hz 合并，短时间内的连续 seek 可以合并为最后一次位置。

Metadata 不包含临时播放 URL、Cookie、Token、完整文件路径和插件句柄。封面使用本地受控资源或已允许的封面引用。

## 7. Desktop Entry

首版 Desktop Entry 使用 D-009 确定的文件名和应用身份。结构如下：

```ini
[Desktop Entry]
Type=Application
Name=ToneFerry
Comment=Multi-source music player
Exec=toneferry %U
TryExec=toneferry
Icon=<app-id>
Terminal=false
StartupNotify=true
Categories=AudioVideo;Audio;Player;
MimeType=audio/mpeg;audio/flac;audio/ogg;audio/wav;audio/x-wav;audio/mp4;audio/aac;audio/x-m4a;audio/x-opus+ogg;
Keywords=music;audio;player;
```

`Exec` 使用 `%U` 支持多个 URI。Desktop Entry 不把 Token、Cookie、网络 URL 和插件参数放入命令行。

文件关联由用户桌面环境决定。安装包提供 Desktop Entry 和 MIME 类型声明，不强制修改用户默认播放器。

## 8. 命令行入口

```text
toneferry [OPTIONS] [URI...]

--version
--help
--diagnose
--safe-mode
--open URI
--new-instance
```

规则如下：

- 无参数启动主实例并显示首页。
- URI 参数提交 OpenFilesCommand。
- `--diagnose` 进入最小诊断界面，不自动播放。
- `--safe-mode` 停用最近变更插件和可选在线 Provider，保留本地播放入口。
- `--new-instance` 只在开发构建或显式用户请求时允许，生产构建默认拒绝或显示说明。
- 未知参数返回可读错误，不创建部分初始化的数据库或插件 Context。

## 9. XDG 路径

```text
XDG_CONFIG_HOME/toneferry/
XDG_DATA_HOME/toneferry/
XDG_CACHE_HOME/toneferry/
XDG_STATE_HOME/toneferry/
XDG_RUNTIME_DIR/toneferry/
```

运行时目录用于 D-Bus 辅助状态、崩溃标记和短期诊断索引。它不保存凭证、Token、Cookie 和长期播放地址。

日志默认写入 State 目录。数据库、插件包、备份和缓存按 21 规定的目录保存。

## 10. 图标和资源安装

安装包至少提供：

```text
/usr/share/applications/<app-id>.desktop
/usr/share/icons/hicolor/scalable/apps/<app-id>.svg
/usr/share/icons/hicolor/16x16/apps/<app-id>.png
/usr/share/icons/hicolor/32x32/apps/<app-id>.png
/usr/share/icons/hicolor/48x48/apps/<app-id>.png
/usr/share/icons/hicolor/64x64/apps/<app-id>.png
/usr/share/icons/hicolor/128x128/apps/<app-id>.png
/usr/share/icons/hicolor/256x256/apps/<app-id>.png
/usr/share/toneferry/plugins/local-file/<version>/...
/usr/share/licenses/<package>/LICENSE
```

SVG、浅色和深色资源由 `assets/branding` 维护。桌面环境选择图标主题时使用统一图标名称。

## 11. Arch PKGBUILD

PKGBUILD 负责：

1. 配置和构建 Release 或 MinSizeRel。
2. 安装二进制、Desktop Entry、图标、插件、许可证和诊断工具。
3. 写入运行时依赖和可选依赖。
4. 执行无图形的安装后契约测试。
5. 校验安装包中的插件签名、Manifest 和文件摘要。

运行时依赖按功能分组：

- Qt Widgets、Qt DBus 和平台 UI 依赖
- FFmpeg
- SQLite3 和 ormpp 运行时需要的库
- libhv Adapter 需要的网络库
- QuickJS/QuickJS-NG Runtime
- CredentialStore Adapter 对应的桌面安全存储库

PKGBUILD 不在安装阶段下载插件、样例音频、Token 或外部脚本。版本、来源、许可证和 SHA-256 摘要写入构建记录。

## 12. 启动恢复和安全模式

应用在开始正常启动前检查上一次运行标记：

- 正常退出会清理标记。
- 非正常退出保留标记，并记录最近阶段。
- 连续崩溃达到阈值后自动进入 safe mode。
- safe mode 停用最近变更插件和可选在线 Provider，保留本地播放和诊断。
- 用户可以在诊断页重新启用插件或恢复正常模式。

恢复流程不自动恢复播放。队列和位置按 21 恢复为 Paused，用户明确点击继续后才创建新的播放会话。

## 13. D-Bus 和桌面故障

- 用户会话 D-Bus 不可用时，UI 和本地播放继续运行，MPRIS 状态标记为 Disabled。
- MPRIS 服务名被其他进程占用时，记录冲突并显示诊断入口。
- OpenFiles 转发超时时，第二进程报告主实例不可用，不删除用户数据。
- Desktop Entry 不存在时，命令行和现有窗口仍可工作。
- 图标缓存刷新失败不阻塞程序安装和播放。
- D-Bus 菜单不可用不会影响应用菜单，因为应用菜单由 Qt Widgets 本地提供。

## 14. 契约验收

| ID | 场景 | 必须观察到 |
|---|---|---|
| DESKTOP-01 | 全新用户环境启动和 URI 打开 | Desktop Entry、图标、文件打开和 MPRIS 身份正确 |
| DESKTOP-02 | 第二次启动并传入多个文件 | 只保留一个主实例，文件按顺序转发并进入队列 |
| DESKTOP-03 | MPRIS Play、Pause、Next、Seek、SetPosition | 命令进入 PlayerService，TrackId 不匹配的定位被忽略 |
| DESKTOP-04 | 播放中 UI、MPRIS 和快捷键同时操作 | 统一 Command，快照 revision 和播放位置一致 |
| DESKTOP-05 | D-Bus 不可用和服务名冲突 | 本地 UI 与播放继续，MPRIS 进入可读故障状态 |
| DESKTOP-06 | 非正常退出、连续崩溃和 safe mode | 队列恢复为暂停，最近变更插件可隔离，诊断入口可用 |
| DESKTOP-07 | PKGBUILD 安装、卸载和升级 | 文件布局、依赖、Desktop Entry、图标、插件和许可证完整 |
| DESKTOP-08 | 不支持 URI、未知命令行参数和错误 MIME | 返回结构化可读错误，不创建部分初始化状态 |
| DESKTOP-09 | Light/Dark 图标主题和高 DPI | 图标在常用尺寸清晰，应用身份和图标名称稳定 |
| DESKTOP-10 | `playerctl` 或等价 MPRIS 客户端控制 | 状态、Metadata、Position 和命令行为与 UI 一致 |
