# 官方本地文件 Provider

[`index.js`](index.js) 实现 S2 首播所需的导入与播放解析。测试用签名 ZIP 在 QuickJS Worker 中加载同一份源码，通过跨进程桥调用父进程的 `LocalMediaHost`，文件后端由夹具提供。桌面 Alpha 已接入生产装配入口；正式签名包、公钥和搜索仍待交付。加载前核对[官方本地包门禁](../../docs/06-JS音源插件与扩展设计.md#v02-官方本地包加载门禁)。

两个入口都从请求接收当前操作的 `assetRef`，通过 `ctx.localMedia` 调用 Host。`importLocal` 将 `describe` 返回的 `asset` 和 `displayName` 转为曲目的 `stableId` 和 `title`。`resolvePlayback` 用 `createPlaybackRef` 的返回值构造包含 `kind` 和 `playbackRef` 的本地解析结果。两个入口都会把 Host 的结构化失败原样交还调用方。路径、文件描述符和媒体字节保留在宿主。 可选 `getLyrics` 须在签名 Manifest 加入 `lyrics` 能力，复用 `localMedia` 权限。Worker 只转交当次歌词回执或错误，歌词正文留在宿主。旧签名包仍可播放，歌词请求返回 `Unsupported`。

初始化、导入、播放解析和关停可通过 `ctx.logger.info` 上报各自的固定事件名。宿主补齐关联信息，事件只包含白名单字段。


## 桌面 Alpha

全栈配置下，`toneferry_desktop` 使用 Arch 本地首播会话，而不是 S1 冒烟源。准备可信发布方已签名的 ZIP 和对应的固定 Ed25519 公钥（64 位十六进制字符），在仓库根目录执行：

```sh
cmake --preset quickjs -DTONEFERRY_BUILD_DESKTOP=ON \
  -DTONEFERRY_BUILD_FFMPEG_ADAPTER=ON -DTONEFERRY_BUILD_QT_AUDIO_OUTPUT=ON \
  -DTONEFERRY_LOCAL_PROVIDER_ARCHIVE=/absolute/path/to/local-provider.zip \
  -DTONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY="YOUR_64_HEX_PUBLIC_KEY"
cmake --build --preset quickjs --target toneferry_desktop
QT_AUDIO_BACKEND=pipewire ./build/quickjs/toneferry_desktop
```

其中公钥占位符须替换为真实值。包与样例作为资源随程序构建，Worker 由程序目录内的固定文件名定位。未提供两项配置时，窗口显示本地源不可用；签名错误亦拒绝启动播放。测试密钥只用于测试目标，不进入桌面生产目标。当前每次播放一首 FLAC；重新选择会取消旧曲，待旧输出收尾后再启动最后一次选择。授权随曲目释放，无持久化曲库。

全栈配置可用 `cmake --install build/quickjs --prefix "$PWD/stage" --component ToneFerryDesktop` 暂存桌面程序和同目录的 Worker。Qt、FFmpeg、QuickJS-NG 等运行库由系统或受信任的部署前缀提供。开发机若将 QuickJS-NG 安装在非系统目录，配置时除 `CMAKE_PREFIX_PATH` 外还可显式设置 `-DCMAKE_INSTALL_RPATH=/absolute/trusted/prefix/lib`；Worker 使用空环境启动，不依赖 `LD_LIBRARY_PATH`。不要把开发机私有路径写入发布包。
