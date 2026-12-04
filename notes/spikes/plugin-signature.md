# 本地插件 Ed25519 签名与验签 PoC

**验证日期：** 2026-12-01

**任务范围：** [S0 决策、环境与技术 Spike](../../docs/17-实施计划与任务拆分.md#s0决策环境与技术-spike)。验证签名输入与验签边界，不发布真实插件或签名工具。

## 构建与执行

[`tools/spikes/plugin_signature.cpp`](../../tools/spikes/plugin_signature.cpp) 是独立探针，默认不参与主工程构建和 CI。Arch Linux 可使用系统 `libsodium` 和 `pkgconf`，配置时不会自动下载依赖。

```bash
cmake -S tools/spikes -B build/signature-spike -G Ninja \
  -DTONEFERRY_SPIKE_PLUGIN_SIGNATURE=ON
cmake --build build/signature-spike --parallel
ctest --test-dir build/signature-spike --output-on-failure
```

## 实现与验证

- 夹具包含原始 Manifest、预先给定的 JCS 结果和内存中的 payload。探针重算原始 Manifest 与全部 payload 的 SHA-256，并对按路径排序的文件集合签名。其域标识仅用于测试，**不生成生产签名或插件包**。
- 使用 libsodium 的 Ed25519 detached API 与临时测试密钥；不输出或落盘密钥，退出时清除应用持有的私钥缓冲区。从夹具签名记录读取实际公钥、重算指纹并验签，再按本地认可的公钥字节区分 `Trusted` 和 `UntrustedSigner`。`keyId` 只和已签名 Manifest 的标签核对，不建立信任。
- 在 `libsodium 1.0.22` 上验证：原样与仅调整 payload 顺序均通过；有效但不受信的公钥返回 `UntrustedSigner`，即便复用受信标签也不会成为 `Trusted`。缺签名记录、不支持的版本或算法、公钥和指纹不一致、更换公钥与对应指纹但保留旧签名、Manifest 或签名字节变化，以及 payload 内容、路径和文件集合变化均返回 `Rejected`。

- 公钥绑定夹具覆盖同钥升级、不同公钥的高版本接管（含另一把全局受信公钥）、首次安装的官方预留 ID 保护，以及没有官方信任时拒绝走用户确认分支。绑定由测试宿主提供，不写入数据库。

## 未覆盖

[06 的生产设计](../../docs/06-JS音源插件与扩展设计.md#签名内容)定义了 `signature.json` 字段及签名消息编码；本探针只处理已解码的内存记录。以下是 PoC 自身未覆盖的事项（主工程后续进展示于下一节）：严格 JSON 解析与规范化、Base64url 解码、`.toneplugin` ZIP 读取与安全解包、用户确认 UI、信任和插件公钥绑定的持久化、正式公钥选定与轮换。生产安装器不得接受探针的测试签名或将其密钥作为信任根。


## S0 内存包门禁（2026-12-02）

[`official_plugin_package.hpp`](../../include/toneferry/core/plugin/official_plugin_package.hpp) 接入主工程，使用生产签名域和现有严格 Manifest 解析器。系统依赖为 libsodium（本机 1.0.22，ISC）及 libzip（本机 1.11.4，BSD）；CMake 使用 pkg-config 查找，CI 安装发行版开发包。

[`plugin_package.cpp`](../../tests/unit/plugin_package.cpp) 使用固定的测试种子在进程中生成测试 Ed25519 公钥和签名，构造 ZIP 内存夹具。夹具签名消息由测试侧独立组装，并可在 Debug、Release 和 ASan/UBSan 中重复验证：

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug -R "official package gate"
```

测试覆盖有效包、压缩方式和条目顺序变化、内容变化、缺失签名、预置公钥不匹配、签名字段错误、官方 ID、入口文件和本地权限限制，以及容器条目数量和单文件大小上限。回归测试覆盖原始路径不一致、目录声明条目数不足、有效 UTF-8 路径、嵌套 ZIP64 资源、ZIP 扩展字段与 JSON 元数据限额及模块字节生命周期。门禁在 libzip 打开之前预检原始目录；运行时可通过共享所有权保留同一份已验签内容。

门禁仅使用 Store 和 Deflate 解码条目；大小和压缩倍率上限无法限制其他解码器的内存。预检也会检查 libzip 可能识别的候选 ZIP 尾记录，在 libzip 打开包之前拒绝超限条目数和可能指向其他中央目录的歧义记录。

验签之后的兼容性和 Host API 授权计划已接入 `prepareOfficialLocalPlugin`；可选 QuickJS 适配器已用签名夹具验证 ESM 启动；正式公钥、实际 Host API 注入、安装记录与版本槽仍待接入。测试密钥仅由测试目标持有，未配置正式公钥时门禁拒绝验证。
