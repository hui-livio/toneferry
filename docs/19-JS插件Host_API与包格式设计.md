# JS 插件 Host API 与包格式设计

**版本：** V1.4 Arch Linux 基线补充  
**模块顺序：** 03 号模块  
**依赖：** 06、11、13、14、16、17  
**目标：** 冻结 Native JS Provider 的包结构、Manifest、Host API、运行时生命周期、资源配额、签名校验和升级回滚流程。

## 1. 设计范围

本模块定义 QuickJS/QuickJS-NG Runtime 与 C++ ProviderHost 之间的边界。Provider 使用 Host API 完成搜索、详情、歌词、歌单、本地文件描述和受控认证动作。网络请求、账号凭证、本地文件、插件存储和播放解析都由宿主执行。

本模块不定义平台的具体接口字段。平台协议字段由各 Provider 实现，结果必须转换成 17 规定的 Core DTO。TypeScript 作为构建期语言的规则见[25 TypeScript 插件开发与构建设计](./25-TypeScript插件开发与构建设计.md)。

## 2. 冻结决策

| 主题 | 决策 |
|---|---|
| 包格式 | 插件使用 `.toneplugin` 容器。容器采用 ZIP 结构，安装前完整解包和校验 |
| 签名 | 使用 Ed25519。签名覆盖规范化 Manifest 和所有有效载荷文件的排序哈希 |
| 信任 | 安装包内置的本地 Provider 使用发行版信任根。用户导入包使用明确导入和签名校验流程 |
| Runtime | 一个插件一个 QuickJS Context 和一个 Plugin Worker。Context 内的 Provider 调用串行化 |
| 网络 | JS 只能调用 `host.http`。Host 按 Manifest 域名、方法、大小、重定向和账号策略执行 |
| 播放 | JS 返回受控的 StreamRequestDraft。宿主验证后生成 `streamRef`，AudioRuntime 只消费 `streamRef` |
| 账号 | JS 只接收脱敏账号上下文和 sessionRef。凭证、原始响应和认证头保留在宿主 |
| 存储 | 插件使用独立的键值空间和配额。插件存储不等同于 SQLite，也不接收秘密凭证 |
| 失败处理 | 初始化、调用、升级或存储迁移失败时可以单独停用插件，不影响其他 Provider 和本地播放 |

## 3. 插件包结构

```text
example.provider.toneplugin
├── manifest.json
├── index.js
├── auth.js                 # 可选
├── resources/              # 可选，封面解析规则或静态数据
├── tests/contract.json     # 可选，契约测试描述
└── signature.json
```

容器中的路径必须使用相对路径和 `/` 分隔符。安装器拒绝绝对路径、目录穿越、重复文件名、符号链接、设备文件和超过配额的压缩包。

单文件大小、解压后总大小、文件数量和压缩倍率由安装器限制。首版建议值为：单文件 16 MiB，解压后总大小 64 MiB，文件数量 256，压缩倍率 100 倍。

## 4. Manifest

### 4.1 Manifest 示例

```json
{
  "manifestVersion": 1,
  "id": "example.provider",
  "version": "1.0.0",
  "displayName": "Example Provider",
  "license": "MIT",
  "runtime": {
    "name": "quickjs-ng",
    "version": "1"
  },
  "api": {
    "host": "1.0",
    "provider": "1.0",
    "auth": "1.0"
  },
  "entry": "index.js",
  "authEntry": "auth.js",
  "capabilities": ["search", "trackDetail", "playback", "lyrics"],
  "permissions": {
    "network": {
      "hosts": ["api.example.com", "media.example.com"],
      "methods": ["GET", "POST"],
      "maxResponseBytes": 8388608
    },
    "storage": {
      "quotaBytes": 4194304,
      "maxKeys": 1024
    },
    "account": {
      "profile": true,
      "refresh": true,
      "signing": false
    },
    "localMedia": false
  },
  "auth": {
    "methods": ["oauth_browser"]
  },
  "signer": {
    "keyId": "toneferry.release.2026"
  }
}
```

### 4.2 字段规则

- `id` 使用反向域名或组织命名空间，安装后不可修改。
- `version` 使用 SemVer。相同 `id` 和 `version` 的内容摘要必须完全一致。
- `runtime`、`api` 和 `manifestVersion` 用于加载前兼容性检查。
- `entry` 必须指向容器内的普通文件，禁止动态拼接入口路径。
- `capabilities` 决定可注册的 Provider 方法。未声明的方法不能被调用。
- `permissions` 是上限。用户授权可以低于 Manifest 声明，但不能扩大权限。
- `network.hosts` 只允许域名和明确端口，不接受通配符路径和 IP 网段。
- `authEntry` 只有声明 `auth` 能力时才允许存在。
- `signer.keyId` 必须能在本地信任根中解析。

### 4.3 能力和权限绑定

| 能力 | 最低权限 |
|---|---|
| `search` | `network` |
| `trackDetail` | `network` |
| `playback` | `network` |
| `lyrics` | `network` |
| `playlist` | `network`，需要账号时加 `account.profile` |
| `auth` | `account` 和认证专用权限 |
| `importLocal` | `localMedia` |

Provider 注册时必须验证能力和权限的组合。Manifest 声明了能力却没有对应权限时，包进入 Disabled 并显示稳定错误码。

## 5. 签名和安装

### 5.1 签名内容

签名消息由以下内容按固定顺序组成：

```text
canonical-manifest.json
manifest.json 的 SHA-256
按 UTF-8 路径排序的 payload 文件名和 SHA-256
```

`signature.json` 自身不参与 payload 哈希。规范化 JSON 使用 UTF-8、固定字段顺序、无多余空格和明确的数字表示。签名算法、摘要算法和 keyId 写入 `signature.json`。

### 5.2 安装流程

```text
导入或下载
  → 读取容器目录
  → 限制路径、大小、文件数和压缩倍率
  → 解析 Manifest
  → 校验签名和 payload 哈希
  → 检查 Runtime、Host API、Provider API 和权限
  → 静态扫描入口和资源
  → staging 目录解包
  → 创建隔离 Context 并执行 smoke initialize
  → 原子移动到版本目录
  → 写入安装记录
  → 按策略启用
```

安装过程使用临时 staging 目录。校验、解包、smoke initialize 或持久化失败时，活动版本保持可用。安装记录包含 packageDigest、signerKeyId、安装时间、Manifest 版本和上一次健康状态。

### 5.3 目录和版本槽

```text
plugins/<plugin-id>/
├── versions/<version>/
├── active -> versions/<version>
├── previous -> versions/<version>
└── state.json
```

活动版本和上一版本保留在本地。升级成功后 `active` 切换到新版本，旧活动版本成为 `previous`。停用、回滚和卸载都先停止 Context，再修改版本槽。

## 6. Runtime 生命周期

### 6.1 状态

```text
Discovered
  → Verified
  → Installed
  → Starting
  → Ready
  → Busy
  → Quiescing
  → Disabled / Failed / Uninstalled
```

`Starting` 执行入口加载、API 注入、Manifest 能力注册和 `initialize`。`Busy` 表示至少有一个 Provider 调用或 Host API 操作在执行。`Quiescing` 拒绝新的业务调用，等待已有调用结束或被取消。

### 6.2 启动和停用

启动时宿主创建新的 Context 和 Worker，注入只读的 `PluginContext`。Context 不能访问宿主指针、Qt 对象、文件描述符或数据库句柄。

停用流程如下：

1. PluginManager 将状态改为 Quiescing。
2. 拒绝新调用。
3. 取消插件相关 OperationContext。
4. 等待 Host API 请求和 JS Promise 结束，超时则销毁 Context。
5. 调用 `dispose`，异常不会阻止销毁。
6. 释放 Worker、Context、临时句柄和未提交的存储事务。
7. 发布 PluginStateChanged。

### 6.3 调用串行化

同一 PluginId 的 Provider 调用进入同一个 Worker 队列。每个调用都有 operationId、deadline 和 cancellation。Host API 的异步结果回到该 Worker 后再恢复 JS Promise。

不同 Provider 可以并发。一个插件超时、死循环或内存超限时，宿主销毁该 Context 并停用该插件，不能阻塞其他插件。

## 7. Host API 公共约定

所有 Host API 调用隐式携带：

```cpp
struct HostCallContext {
    PluginId plugin;
    ProviderId provider;
    OperationId operation;
    SteadyTimePoint deadline;
    CancellationToken cancellation;
    uint64_t authEpoch;
};
```

JS 代码不构造 `HostCallContext`。Runtime 将当前调用上下文绑定到 Host API。

### 7.1 返回值和错误

```javascript
{
  ok: true,
  value: {}
}

{
  ok: false,
  error: {
    code: "deadline_exceeded",
    retryable: true,
    userActionRequired: false,
    messageKey: "network.deadline_exceeded",
    safeDetails: {}
  }
}
```

Host API 失败使用稳定错误码。原始异常、响应正文、请求头和认证资料不返回给 JS。错误对象必须可序列化，不能携带宿主对象。

### 7.2 `host.http`

```javascript
await host.http.request({
  method: "GET",
  url: "https://api.example.com/search",
  query: { q: request.query },
  headers: { "Accept": "application/json" },
  body: null,
  response: { type: "json", maxBytes: 1048576 }
});
```

宿主执行以下检查：

- URL 协议必须为 HTTPS，测试构建可以显式允许受控 HTTP。
- 主机必须匹配 Manifest 的域名和端口策略。
- 每次重定向重新检查协议、主机和端口。
- 跨域重定向移除旧域 Authorization、Cookie 和账号绑定。
- Method 必须在 Manifest 允许列表中。
- 请求、响应、重定向、连接和总 deadline 分别受预算约束。
- JSON、文本和二进制响应分别受 `maxBytes` 和 Manifest 上限约束。
- 音频响应不能作为 JS 大对象返回。媒体播放使用 `StreamRequestDraft` 交给宿主生成 `streamRef`。

请求头由宿主过滤。JS 可以提供平台所需的普通业务头，但不能设置 `Authorization`、`Cookie`、`Set-Cookie`、代理认证和宿主安全头。

### 7.3 `host.account`

```javascript
const account = await host.account.getContext();
// { accountId, profile, authState, authEpoch }

await host.account.requestRefresh({ reason: "expired" });
```

返回结果只包含账号摘要、授权状态、权限摘要和 `authEpoch`。刷新由 AccountService 执行。JS 不读取 Token、Cookie、SecretHandle、原始响应或凭证存储路径。

需要平台签名时，Provider 返回结构化签名请求，由 AccountService 按 Manifest 和账号权限执行。JS 只接收签名结果和请求状态。

### 7.4 `host.localMedia`

只有声明 `localMedia` 权限的 Provider 才能调用：

```javascript
const metadata = await host.localMedia.describe(assetRef);
const playbackRef = await host.localMedia.createPlaybackRef(assetRef);
```

`assetRef` 和 `playbackRef` 是宿主生成的短期不透明引用。Host 校验调用 Provider、当前 operation、授权状态和文件身份。路径、目录、文件描述符和音频字节不进入 JS。

### 7.5 `host.storage`

```javascript
await host.storage.get("settings");
await host.storage.set("settings", value);
await host.storage.remove("settings");
await host.storage.list({ prefix: "cache:" });
await host.storage.batch([...]);
```

存储规则如下：

- 每个 PluginId 和版本迁移空间独立隔离。
- 单值上限 256 KiB，总空间和 key 数由 Manifest 配额限制。
- `batch` 要么全部提交，要么全部失败。
- 写入发生在 DatabaseService 执行域，不持有 JS、网络或 UI 回调。
- 存储 API 拒绝 Token、Cookie、SecretHandle 和认证响应对象的类型标记。
- 停用插件时保留存储。卸载是否删除由用户操作和保留策略决定。

### 7.6 `host.crypto`

首版开放确定性的摘要、编码和随机数能力：

```javascript
await host.crypto.sha256(bytes);
await host.crypto.base64Encode(bytes);
await host.crypto.randomBytes(32);
```

需要凭证参与的签名通过 `host.account` 的受控签名请求执行。JS 不能读取密钥、导出密钥或调用任意动态库。

### 7.7 `host.scheduler`

调度器只提供有界的一次性延迟任务和取消：

```javascript
const timer = host.scheduler.after(1000, () => poll());
await host.scheduler.cancel(timer);
```

每个插件的活动计时器数量、最短间隔和最大延迟由宿主限制。停用、取消或 Context 销毁时所有计时器自动失效。

### 7.8 `host.logger`

日志方法只接受结构化字段：

```javascript
host.logger.info("search.completed", {
  resultCount: 20,
  durationMs: 418
});
```

宿主自动补充 pluginId、providerId、operationId 和版本。字段名、值类型和脱敏规则由宿主控制。原始 URL 查询、请求头、Token、Cookie、验证码和完整本地路径被拒绝或替换为脱敏值。

## 8. Provider API

### 8.1 入口对象

```javascript
export default {
  async initialize(ctx) {},
  async search(ctx, request) {},
  async importLocal(ctx, request) {},
  async getTrackDetail(ctx, request) {},
  async resolvePlayback(ctx, request) {},
  async getLyrics(ctx, request) {},
  async getPlaylist(ctx, request) {},
  async dispose(ctx) {}
};
```

Manifest 未声明的函数不能注册。函数必须返回 JSON 兼容值，二进制数据使用受控字节对象或资源引用。Promise 拒绝必须转换为 ProviderError。

### 8.2 搜索

`search` 输入包含 query、limit、continuation 和可选过滤条件。输出只能包含统一曲目字段、Provider 稳定 ID、版本证据、来源质量和分页游标。Provider 不能返回全局排序结果，SourceManager 负责聚合和排序。

### 8.3 解析播放

Provider 不直接向 Core 返回 `RemotePlayback`。返回值先经过 Host 转换：

```javascript
{
  kind: "remote",
  request: {
    method: "GET",
    url: "https://media.example.com/file",
    headers: { "Accept": "audio/*" }
  },
  protocol: "file",
  seek: { supported: true }
}
```

Host 根据 Manifest、账号状态和 NetworkService 策略校验请求，并生成 17 规定的 `streamRef`。Core 只接收 `PlaybackResolution`。如果平台返回 HLS 或 DASH，Provider 必须声明协议，分段请求继续由 NetworkService 执行。

### 8.4 本地导入

`importLocal` 只能出现在声明 `localMedia` 的 Provider 中。输入为宿主创建的 `assetRef`，输出为统一曲目和本地外部标识。Provider 不能从请求中读取文件路径，也不能自行打开文件。

### 8.5 歌词和歌单

歌词输出使用普通 LRC 或结构化时间轴。逐字歌词进入后续能力，首版不要求 Provider 返回逐字时间。歌单输出使用分页游标和稳定的外部 ID，账号权限由 Host 过滤。

## 9. 认证插件接口

`auth.js` 返回 `AuthAction` 描述用户动作和宿主请求模板：

```javascript
{
  kind: "oauth_browser",
  actionId: "login.start",
  display: { titleKey: "auth.open_browser" },
  browserUrl: "https://login.example.com/authorize?...",
  expiresAt: "2026-11-28T00:00:00Z",
  next: { type: "poll", intervalMs: 1500 }
}
```

浏览器地址、二维码内容和输入字段仍需经过 Host 的域名、字段和时限校验。密码、验证码、Cookie、原始响应和授权码不进入普通 Provider API。完整状态机和凭证保存规则见[16 账号认证与插件转换服务设计](./16-账号认证与插件转换服务设计.md)。

## 10. 资源配额

首版运行时默认配额如下，构建配置可以收紧，不能由插件扩大：

| 资源 | 默认值 | 超限结果 |
|---|---:|---|
| JS Context 内存 | 64 MiB | 销毁 Context，插件停用 |
| 单次 JS 指令预算 | 5,000,000 条 | 取消调用，返回 PluginResourceExceeded |
| 单次 Host 调用 | 5 s 总 deadline | 返回 DeadlineExceeded |
| 活动 Promise | 64 个 | 拒绝新调用 |
| 计时器 | 32 个 | 拒绝新计时器 |
| 插件日志事件 | 100 条/分钟 | 丢弃超额日志并计数 |
| 存储空间 | Manifest 配额，默认 4 MiB | 返回 StorageQuotaExceeded |

网络读取、认证轮询和播放解析仍受 17 的 OperationContext 约束。资源超限后必须取消子任务并释放 Context 资源。

## 11. 升级、迁移和回滚

### 11.1 升级

升级前保留活动版本和上一版本。新版本通过签名、API、权限、smoke initialize 和最小契约测试后，进入待启用状态。

如果 Manifest 声明了存储迁移，宿主在独立事务中调用：

```javascript
await migrateStorage({ fromVersion, toVersion });
```

迁移失败时事务回滚，活动版本和存储继续使用旧版本。迁移成功后切换 `active`，再启动新的 Provider Context。

### 11.2 回滚

回滚先停用当前 Context，恢复 `previous` 版本和对应的存储版本。旧版本无法读取新存储时，宿主使用迁移快照或保留只读状态，并向 UI 报告可操作错误。

插件回滚不能删除账号、队列、收藏和播放历史。插件卸载只处理自己的包和私有存储。

## 12. 生命周期契约测试

| ID | 场景 | 必须观察到 |
|---|---|---|
| PLUGIN-02 | 包内路径穿越、符号链接、重复文件、压缩炸弹和错误签名 | 安装器拒绝包，活动版本保持可用 |
| PLUGIN-03 | Manifest 声明能力与权限不匹配 | Provider 不注册，显示稳定兼容错误 |
| PLUGIN-04 | 插件无限循环、超额内存、Promise 泄漏和计时器泄漏 | 只销毁并停用该插件，其他 Provider 继续运行 |
| PLUGIN-05 | HTTP 跨域重定向和敏感头注入 | 重定向重新校验，旧域认证头不外泄，宿主安全头不可覆盖 |
| PLUGIN-06 | Provider 返回任意 URL、音频大对象或原始认证响应 | Host 拒绝不合规结果，只允许 streamRef、资源引用和脱敏字段 |
| PLUGIN-07 | 升级期间 Context 启动失败和存储迁移失败 | 旧版本继续可用，active/previous 状态一致 |
| PLUGIN-08 | 停用时存在网络、定时器、Promise 和存储事务 | 新调用被拒绝，旧调用取消，句柄失效，事务不产生半提交 |
| PLUGIN-09 | 无 UI 宿主加载、搜索、解析、本地导入和认证动作 | Core 独立运行，不链接 UI，所有返回值符合 17 的 DTO |

## 13. 与现有模块的关系

- 06 保留插件边界和 Provider 能力总览，具体 Manifest、Host API 和包格式以本文件为准。
- 11 执行 `host.http` 的域名、TLS、重定向、缓存、流式读取和重试策略。
- 16 执行 `auth.js` 返回的动作、SecretHandle、账号刷新和 CredentialStore 操作。
- 17 约束 OperationContext、ServiceError、streamRef、LocalPlayback 和事件发布。
- 14 使用 PluginPackageFormatVersion、PluginSignatureVersion、HostApiVersion 和 RuntimeVersion 进行兼容校验。
- 07 使用 PLUGIN-02 到 PLUGIN-09 作为插件发布阻断项。
