# 官方本地文件 Provider

[`index.js`](index.js) 实现 S2 首播所需的导入与播放解析。测试用签名 ZIP 在 QuickJS Worker 中加载同一份源码，使用受控 Host 替身调用两个入口。正式签名、持续运行的 Worker、实际 Host API 注入和搜索待接入。加载前核对[官方本地包门禁](../../docs/06-JS音源插件与扩展设计.md#v02-官方本地包加载门禁)。

两个入口都从请求接收当前操作的 `assetRef`，通过 `ctx.host.localMedia` 调用 Host。`importLocal` 将 `describe` 返回的 `asset` 和 `displayName` 转为曲目的 `stableId` 和 `title`。`resolvePlayback` 用 `createPlaybackRef` 的返回值构造包含 `kind` 和 `playbackRef` 的本地解析结果。两个入口都会把 Host 的结构化失败原样交还调用方。路径、文件描述符和媒体字节保留在宿主。
