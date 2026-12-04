# 官方本地文件 Provider

此目录预留给 V0.2 随包的生产 JS 插件，尚无可安装包。签名测试夹具和[独立样例预览](../../notes/sample-preview.md)不代替该插件。加载前核对[官方本地包门禁](../../docs/06-JS音源插件与扩展设计.md#v02-官方本地包加载门禁)。

本地 Provider 只使用获准的 `host.localMedia`、`host.storage` 和 `host.logger`；只接收用户选择所产生的受控引用与白名单元数据，不接收路径、文件描述符或媒体字节。
