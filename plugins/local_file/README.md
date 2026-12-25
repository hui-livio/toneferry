# 官方本地文件 Provider

[`manifest.json.in`](manifest.json.in) 是插件清单源。签名前由打包方填入受信任的 `@SIGNER_KEY_ID@`，与签名记录中的 keyId 一致。只有测试构建填入 `toneferry.test`。清单不携带公钥，宿主仍按官方 ID 和预置公钥验签。正式构建绑定[仓库公钥](../../keys/official-plugin.pub)，见[官方本地包门禁](../../docs/06-JS音源插件与扩展设计.md#v02-官方本地包加载门禁)。

Worker 加载 [`index.js`](index.js) 的默认导出。导入、播放和歌词方法接收 `(ctx, { assetRef })`，只使用当次调用的授权引用。Host 返回失败时，方法原样转交结构化错误。路径、文件描述符、媒体字节和歌词正文始终留在宿主。

| 清单能力 | JS 方法 | 通过 `ctx.localMedia` 调用 | 成功结果 |
|---|---|---|---|
| `importLocal` | `importLocal` | `describe` | `asset` 和 `displayName` 映射为 `stableId` 和 `title` |
| `playback` | `resolvePlayback` | `createPlaybackRef` | `kind` 为 `local`，`playbackRef` 由宿主在开流时复核 |
| `lyrics` | `getLyrics` | `getLyrics` | 仅转交当次回执 |

`initialize(ctx)` 与 `dispose(ctx)` 是生命周期钩子。测试构建从同一清单派生不含 `lyrics` 的旧包，仍可导入和播放，歌词请求返回 `Unsupported`。旧包请求搜索也返回 `Unsupported`。

1.1.0 新包声明 Host / Provider API 1.1 和 `search`。提交搜索时，`search(ctx, {queryRef})` 调用 `ctx.localMedia.query(queryRef)` 并返回本次回执。宿主按原授权查询，关键词、游标、结果和选播标识均留在宿主。每次追加 20 项以内，按标题、艺术家和专辑字面匹配。只有启用的本地音源能接收查询。

初始化、导入、播放解析和关停可通过 `ctx.logger.info` 上报各自的固定事件名。宿主补齐关联信息，事件只包含白名单字段。

## 独立打包与复验

在仓库根使用 Python 3 和系统 libsodium，无需构建宿主或测试夹具。打包器只接受本目录的官方本地清单字段、稳定版三段版本号和单个入口。相同输入字节和签名生成相同的 ZIP，命令打印整包 SHA-256。测试和外部签名请使用不同的输出目录，每个目录一次只运行一个打包进程。命令失败时停止后续安装，目录内可能保留上次产物。

以下测试包使用公开的固定种子，只供隔离验收。最后三条命令需已构建的生产暂存工具，`build` 指向相应构建目录。

```sh
out="$(mktemp -d)"
python3 plugins/local_file/package.py --test --output "$out"
build=build/round28-offline
"$build/toneferry_stage_local_provider" "$out/local-provider.toneplugin" \
  "$(cat "$out/test-public-key.hex")" "$out/stage"
cmp "$out/local-provider.toneplugin" "$out/stage/distributed/local-provider.zip"
sha256sum "$out/local-provider.toneplugin" "$out/stage/distributed/local-provider.zip"
```

可使用[密钥管理工具](../../tools/signing_keys.md)签发、备份、跨设备转移和恢复 Ed25519 密钥。正式公钥仍须独立核准。

外部签名由受信任的可执行程序负责。设置签名程序路径、发布方 ID 和从可信渠道获得的 64 位十六进制公钥后执行以下命令。

```sh
python3 plugins/local_file/package.py --output "$PWD/build/provider-external" \
  --signer "$SIGNER" --key-id "$SIGNER_KEY_ID" --public-key "$PINNED_PUBLIC_KEY"
```

程序通过标准输入读取完整的 `ToneFerry-Plugin-Signature-V1` 二进制消息，向标准输出仅写入 64 字节 Ed25519 原始签名，成功时退出码为零。私钥由外部程序保管。打包器拒绝测试 ID 和内置测试公钥，按给定公钥验签后才写入归档。外部签名接通本身不代表正式信任已获批准。使用预置公钥按上述暂存流程复验，安装时将 `.toneplugin` 的原始字节复制为 `local-provider.zip`，禁止重压缩。

## 普通 Release 默认音源

`release` 使用本目录内的 `local-provider.toneplugin`。仅更新已签名归档及其匹配的源码，禁止放入私钥。修改入口或清单后须重新签名，`toneferry.local_media.distribution` 会比对归档与源码。显式指定的包和公钥仍成对使用，独立构建目录可避免测试和正式输入混用。

标准 Release 构建在 Core 验签后将发行版本部署到 `bin/../share/toneferry/plugins/local-file/`，与安装树保持相同相对位置。可执行目录与工作目录相互独立。定制安装布局时请使用 `cmake --install` 提供完整前缀。

## 正式音源构建

先核对发布方 `toneferry.official` 和独立留存的公钥指纹。在可信签名机的仓库根目录执行。脚本只从本机终端读取签名口令。另一台机器可以直接使用相同的已签名归档构建，无需复制签名私钥。

```sh
TONEFERRY_SIGNER_ID=toneferry.official python3 -I -B plugins/local_file/package.py \
  --signer "$PWD/tools/toneferry-key" --key-id toneferry.official \
  --public-key "$(cat keys/official-plugin.pub)" --output "$PWD/build/provider-official"
```

使用精简 FFmpeg 和原生 PipeWire。在构建机上将已签名的原始文件放到 `build/provider-official/local-provider.toneplugin`，核对整包摘要后执行。已有不同公钥绑定的测试用户配置须与正式配置隔离，不能直接换钥。

```sh
export PKG_CONFIG_PATH="${TONEFERRY_LOCAL_FFMPEG_PREFIX:?}/lib/pkgconfig"
cmake --preset official-release
cmake --build --preset official-release
export TONEFERRY_CI_PLAYBACK_LIBRARIES="$PWD/build/official-release/playback-libs.txt"
dbus-run-session -- ./scripts/with_ci_audio.sh ctest --preset official-release --no-tests=error --output-on-failure
```

`official-release` 使用独立构建目录并启用 `TONEFERRY_OFFICIAL_PROVIDER`。覆盖公钥或缺包会导致配置失败，错误签名由 Core 在暂存时拒绝。分发测试比对当前清单和脚本，并检查测试包与正式包不能互换。普通 Release 默认使用仓库内的签名包，显式测试签名构建沿用原配置。音源签名不涵盖宿主可执行文件或安装包。

## 桌面 Alpha

本地音源只使用宿主授权流。先按[离线验收说明](../../docs/07-测试与验收文档.md)准备关闭网络协议的精简 FFmpeg，设置 `TONEFERRY_LOCAL_FFMPEG_PREFIX`。此路径采用原生 PipeWire，普通调试配置仍保留 Qt 音频对照。准备可信发布方签名的 ZIP 和预置 Ed25519 公钥（64 个十六进制字符）。在仓库根目录执行以下命令，将播放器与独立音源安装到同一个临时前缀。

```sh
export PKG_CONFIG_PATH="${TONEFERRY_LOCAL_FFMPEG_PREFIX:?}/lib/pkgconfig"
cmake --preset quickjs -B build/local-only -DTONEFERRY_BUILD_DESKTOP=ON \
  -DTONEFERRY_BUILD_FFMPEG_ADAPTER=ON -DTONEFERRY_BUILD_QT_AUDIO_OUTPUT=OFF -DTONEFERRY_DESKTOP_PIPEWIRE=ON \
  -DTONEFERRY_LOCAL_PROVIDER_ARCHIVE=/absolute/path/to/local-provider.toneplugin \
  -DTONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY="YOUR_64_HEX_PUBLIC_KEY"
cmake --build build/local-only
cmake --install build/local-only --prefix "$PWD/stage" --component ToneFerryDesktop
python3 tools/check_runtime_dependencies.py "$PWD/stage/bin" --local-only
./stage/bin/toneferry
```

公钥占位符须替换为可信值。构建时校验官方 ID、公钥、签名、完整性和版本兼容性。安装后的 `share/toneferry/plugins/local-file/distributed` 相对链接指向签名版本目录，其中含 `local-provider.zip`。[加载器](../../src/ui/desktop/services/local_provider_package.cpp)从可执行目录定位它并复核签名与目录版本。Worker 位于程序同目录，执行前再次校验。缺包、版本不符或未配置时窗口显示音源不可用。样例音频仍作为 Qt 资源随程序构建。

### 离线升级与回滚

`distributed` 指向随包版本。首次启用时导入该包。此后普通启动遵循数据库里的活动槽，替换安装目录不会自动改变用户的选择。退出桌面后只执行需要的维护命令。

- `toneferry --upgrade-local-provider` 导入当前发行包。已有 1.0 包的用户用此命令切到带搜索的 1.1.0。
- `toneferry --rollback-local-provider` 重新验证上一版并交换双槽。缺上一版、校验失败或桌面仍在运行时返回非零。

[会话](../../src/platform/arch/local_playback_session.cppm)遵循已提交的启停状态。停用时正常启动不读取归档，也不启动 Worker。维护操作仍需验签，保持停用。再次启用时重新读取已选版本，Worker 初始化和状态写入成功后才可播放。参见[版本事务](../../docs/12-数据访问与持久化详细设计.md#插件事务)。不要将测试密钥或测试包用于发行。

Qt、FFmpeg、QuickJS-NG 等运行库由系统或受信任的部署前缀提供。开发机若将 QuickJS-NG 安装在非系统目录，配置时除 `CMAKE_PREFIX_PATH` 外还可显式设置 `-DCMAKE_INSTALL_RPATH=/absolute/trusted/prefix/lib`；Worker 使用空环境启动，不依赖 `LD_LIBRARY_PATH`。不要把开发机私有路径写入发布包。
