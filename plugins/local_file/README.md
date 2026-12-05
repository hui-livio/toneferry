# 官方本地文件 Provider

[`index.js`](index.js) 实现 S2 首播所需的导入与播放解析。测试用签名 ZIP 在 QuickJS Worker 中加载同一份源码，通过跨进程桥调用父进程的 `LocalMediaHost`，文件后端由夹具提供。生产装配、正式签名和搜索待接入。加载前核对[官方本地包门禁](../../docs/06-JS音源插件与扩展设计.md#v02-官方本地包加载门禁)。

两个入口都从请求接收当前操作的 `assetRef`，通过 `ctx.localMedia` 调用 Host。`importLocal` 将 `describe` 返回的 `asset` 和 `displayName` 转为曲目的 `stableId` 和 `title`。`resolvePlayback` 用 `createPlaybackRef` 的返回值构造包含 `kind` 和 `playbackRef` 的本地解析结果。两个入口都会把 Host 的结构化失败原样交还调用方。路径、文件描述符和媒体字节保留在宿主。

初始化、导入、播放解析和关停可通过 `ctx.logger.info` 上报各自的固定事件名。宿主补齐关联信息，事件只包含白名单字段。
