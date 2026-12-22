# 官方本地文件 Provider

[`manifest.json.in`](manifest.json.in) 是插件清单源。签名前由打包方填入受信任的 `@SIGNER_KEY_ID@`，与签名记录中的 keyId 一致。只有测试构建填入 `toneferry.test`。清单不携带公钥，宿主仍按官方 ID 和预置公钥验签。独立打包及正式签名待交付，见[官方本地包门禁](../../docs/06-JS音源插件与扩展设计.md#v02-官方本地包加载门禁)。

Worker 加载 [`index.js`](index.js) 的默认导出。下表各媒体方法接收 `(ctx, { assetRef })`，只使用当次调用的授权引用。Host 返回失败时，方法原样转交结构化错误。路径、文件描述符、媒体字节和歌词正文始终留在宿主。

| 清单能力 | JS 方法 | 通过 `ctx.localMedia` 调用 | 成功结果 |
|---|---|---|---|
| `importLocal` | `importLocal` | `describe` | `asset` 和 `displayName` 映射为 `stableId` 和 `title` |
| `playback` | `resolvePlayback` | `createPlaybackRef` | `kind` 为 `local`，`playbackRef` 由宿主在开流时复核 |
| `lyrics` | `getLyrics` | `getLyrics` | 仅转交当次回执 |

`initialize(ctx)` 与 `dispose(ctx)` 是生命周期钩子。测试构建从同一清单派生不含 `lyrics` 的旧包，仍可导入和播放，歌词请求返回 `Unsupported`。搜索分派和 JS 实现尚未交付，清单不声明 `search`。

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
