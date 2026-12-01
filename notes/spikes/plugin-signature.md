# 本地插件 Ed25519 签名与验签 PoC

**验证日期：** 2026-12-01

**任务范围：** [单人开发计划](../../docs/17-实施计划与任务拆分.md#第一周)的第一周第 6 项。验证签名输入与验签边界，不发布真实插件或签名工具。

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

[06 的生产设计](../../docs/06-JS音源插件与扩展设计.md#签名内容)定义了 `signature.json` 字段及签名消息编码；本探针只处理已解码的内存记录。尚未实现严格 JSON 解析与规范化、Base64url 解码、`.toneplugin` ZIP 读取与安全解包、用户确认 UI、信任和插件公钥绑定的持久化、正式公钥选定与轮换。生产安装器不得接受探针的测试签名或将其密钥作为信任根。
