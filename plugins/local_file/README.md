# 官方本地文件 Provider

[`index.js`](index.js) 实现 S2 首播所需的导入与播放解析。测试用签名 ZIP 在 QuickJS Worker 中加载同一份源码，通过跨进程桥调用父进程的 `LocalMediaHost`，文件后端由夹具提供。桌面 Alpha 已接入生产装配入口；正式签名包、公钥和搜索仍待交付。加载前核对[官方本地包门禁](../../docs/06-JS音源插件与扩展设计.md#v02-官方本地包加载门禁)。

导入和播放解析两个入口都从请求接收当前操作的 `assetRef`，通过 `ctx.localMedia` 调用 Host。`importLocal` 将 `describe` 返回的 `asset` 和 `displayName` 转为曲目的 `stableId` 和 `title`。`resolvePlayback` 用 `createPlaybackRef` 的返回值构造包含 `kind` 和 `playbackRef` 的本地解析结果。两个入口都会把 Host 的结构化失败原样交还调用方。路径、文件描述符和媒体字节保留在宿主。 可选 `getLyrics` 须在签名 Manifest 加入 `lyrics` 能力，复用 `localMedia` 权限。Worker 只转交当次歌词回执或错误，歌词正文留在宿主。旧签名包仍可播放，歌词请求返回 `Unsupported`。

初始化、导入、播放解析和关停可通过 `ctx.logger.info` 上报各自的固定事件名。宿主补齐关联信息，事件只包含白名单字段。

## 桌面 Alpha

准备可信发布方签名的 ZIP 和预置 Ed25519 公钥（64 个十六进制字符）。在仓库根目录执行以下命令，将播放器与独立音源安装到同一个临时前缀。

```sh
cmake --preset quickjs -DTONEFERRY_BUILD_DESKTOP=ON \
  -DTONEFERRY_BUILD_FFMPEG_ADAPTER=ON -DTONEFERRY_BUILD_QT_AUDIO_OUTPUT=ON \
  -DTONEFERRY_LOCAL_PROVIDER_ARCHIVE=/absolute/path/to/local-provider.zip \
  -DTONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY="YOUR_64_HEX_PUBLIC_KEY"
cmake --build --preset quickjs
cmake --install build/quickjs --prefix "$PWD/stage" --component ToneFerryDesktop
QT_AUDIO_BACKEND=pipewire ./stage/bin/toneferry
```

公钥占位符须替换为可信值。构建时校验官方 ID、公钥、签名、完整性和版本兼容性。安装后的 `share/toneferry/plugins/local-file/distributed` 相对链接指向签名版本目录，其中含 `local-provider.zip`。[加载器](../../src/ui/desktop/services/local_provider_package.cpp)从可执行目录定位它并复核签名与目录版本。Worker 位于程序同目录，执行前再次校验。缺包、版本不符或未配置时窗口显示音源不可用。样例音频仍作为 Qt 资源随程序构建。

`distributed` 只标识随包发行版本。[会话](../../src/platform/arch/local_playback_session.cppm)启动时先读已提交的启停状态。停用期间不读取安装包、不启动 Worker。显式启用从当前安装前缀重新加载，验签、Worker 初始化和状态提交均成功后才可播放。签名变化、缺包或写入失败时保持不可用。旧版保留和切换中断恢复见 [T12.3](../../docs/19-并行开发计划.md#任务和责任)。不要将测试密钥或测试包用于发行。

Qt、FFmpeg、QuickJS-NG 等运行库由系统或受信任的部署前缀提供。开发机若将 QuickJS-NG 安装在非系统目录，配置时除 `CMAKE_PREFIX_PATH` 外还可显式设置 `-DCMAKE_INSTALL_RPATH=/absolute/trusted/prefix/lib`；Worker 使用空环境启动，不依赖 `LD_LIBRARY_PATH`。不要把开发机私有路径写入发布包。
