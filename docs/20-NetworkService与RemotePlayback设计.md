# NetworkService 与 RemotePlayback 设计

**版本：** V1.4 Arch Linux 基线补充  
**模块顺序：** 04 号模块  
**依赖：** 11、17、18、19  
**目标：** 冻结 HTTP 请求、凭证注入、代理、重定向、缓存、限流、分段流、Range、seek 和 `streamRef` 的生命周期。

## 1. 设计范围

本模块覆盖 `NetworkService`、libhv Adapter、HTTP 请求策略、远程播放描述和受控字节流。Provider 通过 19 规定的 `host.http` 调用 NetworkService，AudioRuntime 通过 `streamRef` 打开远程媒体。

本模块不定义具体 Provider 的平台字段。Provider 只提交受 Host API 约束的请求草案，NetworkService 负责协议、安全、账号、缓存、重试和流读取。

## 2. 冻结决策

| 主题 | 决策 |
|---|---|
| 网络入口 | 所有远程请求通过 NetworkService。Provider、FFmpeg 和 AudioRuntime 不创建 socket |
| 凭证 | Cookie、Token 和签名头由 AccountService/CredentialStore 注入。Provider 不能设置原始认证头 |
| URL | 请求 URL 经过协议、域名、端口、DNS 地址和重定向策略校验 |
| 代理 | 默认使用用户会话的系统代理配置。请求不能通过插件参数绕过代理策略 |
| 重试 | SafeRead 才允许有限重试。非幂等操作使用 Never，结果不明时返回 OutcomeUnknown |
| 缓存 | 公共缓存与账号私有缓存分区。登录响应、凭证、签名 URL 和媒体字节不进入普通缓存 |
| 播放 | Provider 的请求草案转换为内存中的 `streamRef`。AudioRuntime 只使用经过会话和代次绑定的引用 |
| 分段流 | HLS、DASH 和 Range 子请求继续经过 NetworkService，不能由 FFmpeg 直接联网 |
| 过期 | `streamRef`、授权代次和源有效期失效后，SourceManager 负责重新解析 |
| 取消 | 请求、重定向、读取、分段请求和缓存填充共享 OperationContext 的取消令牌 |

## 3. 请求类型

### 3.1 请求描述

```cpp
enum class RequestPurpose {
    Search,
    TrackDetail,
    Lyrics,
    Playlist,
    AuthAction,
    PlaybackManifest,
    PlaybackSegment,
    PlaybackRange,
};

enum class ReplayPolicy {
    Never,
    SafeRead,
};

enum class ResponseKind {
    Json,
    Text,
    Bytes,
    Stream,
};

struct HttpRequest {
    RequestPurpose purpose;
    std::string method;
    Url url;
    HeaderMap ordinaryHeaders;
    Body body;
    ResponseKind responseKind;
    size_t maxResponseBytes;
    ReplayPolicy replay;
    std::optional<AccountId> account;
    OperationContext operation;
};
```

`ordinaryHeaders` 只允许平台业务所需的普通字段。`Authorization`、`Cookie`、`Set-Cookie`、代理认证、Host、Content-Length 和宿主安全头由 NetworkService 管理。

### 3.2 响应描述

```cpp
struct HttpResponse {
    int status;
    HeaderMap safeHeaders;
    Body body;
    CacheStatus cache;
    RedirectTrace redirectTrace;
};
```

响应头按白名单返回。认证头、Cookie、代理头和内部追踪字段不会进入 Provider DTO。`Body` 受 `maxResponseBytes` 和 Manifest 权限限制。

### 3.3 结果和错误

```cpp
enum class NetworkErrorCode {
    InvalidUrl,
    PolicyDenied,
    DnsFailed,
    PrivateAddressDenied,
    TlsFailed,
    ProxyFailed,
    RedirectDenied,
    ConnectionFailed,
    ReadTimeout,
    ResponseTooLarge,
    MalformedResponse,
    RateLimited,
    CredentialExpired,
    AuthRequired,
    StreamExpired,
    SeekUnsupported,
    SegmentFailed,
    Cancelled,
    DeadlineExceeded,
    OutcomeUnknown,
};
```

NetworkError 转换为 17 的 `ServiceError` 时必须保留错误类别、是否可重试、是否需要用户操作以及 Provider 和 Source 关联。原始 URL 查询、响应正文和认证字段只进入受控诊断摘要。

## 4. 请求生命周期

```text
ProviderHost 生成请求
  → OperationContext 校验
  → Manifest 域名和权限校验
  → URL 规范化
  → DNS 和地址策略校验
  → 代理选择
  → AccountService 凭证租约
  → Cookie、Token 和签名头注入
  → 限流和并发配额
  → libhv Adapter
  → TLS、重定向和响应策略
  → Body/Stream 适配
  → 脱敏结果或受控错误
```

NetworkService 在每个阶段检查取消和 deadline。阶段完成后不能重新分配已经消耗的重试预算。

### 4.1 OperationContext 绑定

请求开始时保存以下绑定：

```cpp
struct NetworkOperationBinding {
    OperationId operation;
    ProviderId provider;
    std::optional<AccountId> account;
    uint64_t authEpoch;
    RequestPurpose purpose;
    CancellationToken cancellation;
    SteadyTimePoint deadline;
};
```

响应回调只有在 operation 未取消、authEpoch 仍然有效并且父操作未终态时才能交付。账号注销、权限变化和插件停用都会使旧绑定失效。

## 5. URL、DNS 和重定向安全

### 5.1 URL 规范化

NetworkService 先解析 URL，再执行以下检查：

- 只接受 HTTPS。测试构建可以通过显式信任配置允许 HTTP。
- 主机名转为小写并使用规范化的 IDNA 表示。
- 拒绝用户名、密码、非标准控制字符和不支持的协议。
- 端口必须是 Manifest 或宿主策略允许的端口。
- Host API 提供的域名必须匹配 Provider 的 Manifest。
- 请求路径和查询参数保留给 Provider，日志使用脱敏摘要。

### 5.2 DNS 和地址策略

解析结果逐个校验。默认拒绝 loopback、link-local、私有网段、未指定地址、广播地址、保留地址和本地 Unix socket 映射。每次连接前重新校验解析结果，避免 DNS rebinding 绕过域名策略。

本地开发和测试服务使用显式测试信任配置。测试配置不会进入正式插件 Manifest，也不会由普通插件自行开启。

### 5.3 重定向

每次重定向消耗 `redirectsRemaining`，默认最多 5 次。新目标重新执行协议、域名、端口、DNS 和地址策略。

同一受信任主域下的重定向可以保留普通业务头。跨主机或跨站点时移除 Authorization、Cookie、签名头和账号绑定，由新目标重新执行凭证策略。认证交换和一次性授权码请求不自动跟随跨域重定向。

## 6. TLS、代理和 Cookie

### 6.1 TLS

TLS 校验使用系统或应用配置的信任根。证书错误、主机名不匹配、协议降级和过期证书返回 TlsFailed。插件不能关闭证书验证，也不能替换全局信任根。

测试环境可以注入 Mock TLS Adapter。测试信任根只在测试进程中生效。

### 6.2 代理

NetworkService 读取用户会话的代理配置，并将代理选择记录为脱敏诊断字段。插件请求不能携带代理地址、代理账号或 `NO_PROXY` 覆盖规则。

代理认证由平台适配器或系统代理完成。代理密码不进入 Provider、日志、缓存和普通错误 DTO。

### 6.3 Cookie 和凭证租约

AccountService 为一次请求创建短期 `CredentialLease`：

```cpp
struct CredentialLease {
    ProviderId provider;
    AccountId account;
    uint64_t authEpoch;
    SteadyTimePoint expiresAt;
    CredentialScope scope;
};
```

NetworkService 使用租约从 CredentialStore 读取内部凭证并生成请求头。Provider 只获得请求成功、需要刷新或认证失败的结果。

Cookie Jar 按 Provider、AccountId 和 authEpoch 隔离。注销或权限变化先使旧租约和旧 Cookie 分区不可读，再清理内存和磁盘。

## 7. 重试、限流和并发

### 7.1 重试规则

只有 `SafeRead` 请求可以在以下条件下重试：

- 连接建立前失败
- 临时 DNS 或代理失败
- 429 且服务端提供 Retry-After
- 可恢复的 502、503 或 504
- 读流出现明确的可重试断开，并且媒体协议支持重新定位

默认退避使用带抖动的指数退避。退避不能超过父 operation 的剩余 deadline。

以下操作使用 `Never`：

- 短信发送
- 登录提交
- 一次性授权码交换
- 账号绑定和解绑
- 任何可能改变服务端状态的 Provider 请求

请求已经发出但结果未知时返回 OutcomeUnknown。NetworkService 不把它交给自动回退逻辑。

### 7.2 限流

限流桶按以下层级组合：

```text
Provider → Account → Host → RequestPurpose
```

每层都有并发数、每秒请求数和队列长度。超出队列长度返回 RateLimited，拒绝继续堆积任务。播放读取和用户搜索使用不同的优先级，播放当前会话优先于后台预取和推荐请求。

### 7.3 并发取消

取消一个 Provider 请求时，只取消该 operation 的网络任务和响应交付。取消搜索不能取消同一 Provider 的播放流。取消插件时，取消该插件的所有 operation 和流引用。

## 8. 缓存

### 8.1 分区

缓存分为公共分区和账号私有分区。私有键至少包含：

```text
providerId
accountId
authEpoch
requestPurpose
normalizedMethod
normalizedUrl
safeRequestHeaders
requestBodyDigest
representation
```

无法确定响应是否与身份相关时，不写入公共缓存。

### 8.2 缓存对象

允许缓存：

- 不带凭证的搜索结果
- Provider 明确标记为公共的详情和歌词
- 带明确 TTL 的公开封面元数据
- Provider 公开的分页结果

禁止缓存：

- 登录响应
- Token、Cookie 和 SecretHandle
- 签名播放 URL
- RemotePlayback、streamRef 和媒体字节
- 私人歌单进入公共分区

### 8.3 失效

缓存条目同时受 HTTP Cache-Control、Provider 策略和本地最大 TTL 限制。注销、权限变化和账号刷新成功后递增 authEpoch，使旧私有分区不可读。迟到响应不能回填已失效分区。

缓存命中不绕过权限校验。读取缓存前仍然验证当前 Provider、AccountId 和 authEpoch。

## 9. RemotePlayback 和 streamRef

### 9.1 StreamRequestDraft

Provider 在 JS 中返回请求草案：

```cpp
struct StreamRequestDraft {
    RequestPurpose purpose = RequestPurpose::PlaybackManifest;
    std::string method;
    Url url;
    HeaderMap ordinaryHeaders;
    StreamProtocol protocol;
    SeekPolicy seek;
    std::optional<UtcTimePoint> expiresAtHint;
};
```

`StreamRequestDraft` 只存在于 ProviderHost 和 NetworkService。它不会进入 UI、SQLite、普通日志或 AudioRuntime。

### 9.2 StreamRefRegistry

Host 校验草案后创建内存注册项：

```cpp
struct StreamRefEntry {
    std::string streamRef;
    ProviderId provider;
    std::optional<AccountId> account;
    uint64_t authEpoch;
    PlaybackSessionId session;
    PlaybackGeneration generation;
    RequestPolicy policy;
    StreamProtocol protocol;
    SeekPolicy seek;
    UtcTimePoint expiresAt;
    SteadyTimePoint createdAt;
    SteadyTimePoint maxLifetime;
};
```

`streamRef` 使用高熵随机值，不从 URL、SourceId 或账号 ID 派生。注册表只在内存中保存，进程退出、注销、插件停用、session 结束或 generation 失效时删除。

同一 `streamRef` 可以在同一 session 和 generation 内多次打开，用于 Range seek 和分段媒体。跨 session、跨 generation 或 authEpoch 变化时必须拒绝，并要求 SourceManager 重新解析。

### 9.3 打开远程流

```cpp
class IRemoteStreamService {
public:
    virtual ~IRemoteStreamService() = default;
    virtual Result<IByteStream> openStream(
        const RemotePlayback&,
        const OperationContext&) = 0;
};
```

`openStream` 执行以下步骤：

1. 查找 `streamRef`。
2. 校验 Provider、账号、authEpoch、session、generation 和 deadline。
3. 重新获取当前 CredentialLease。
4. 根据协议建立普通文件、Range、HLS 或 DASH 流。
5. 为所有子请求复用相同的域名、凭证、限流和取消策略。
6. 返回带 `read`、`seek` 和 `cancel` 的受控 `IByteStream`。

## 10. 流协议

### 10.1 普通文件和 Range

服务器支持 Range 时，`seek` 创建新的 Range 请求，旧读取器取消。服务器不支持 Range 时，SeekPolicy 标记为 Unsupported，AudioRuntime 保留当前播放位置。

Range 请求需要校验 `Content-Range`、实体长度和 ETag。响应与请求目标不一致时返回 MalformedResponse，不能交给 FFmpeg。

### 10.2 HLS

HLS Manifest 和媒体分段由 NetworkService 获取。分段 URL 继承 Provider、账号、authEpoch、session、generation 和域名策略。跨域分段必须重新授权，禁止继承旧域认证头。

Manifest 刷新使用独立的 SafeRead 预算。密钥 URI 和加密分段按相同的域名和凭证策略处理。首版不支持 DRM，遇到受保护内容返回 Unsupported。

### 10.3 DASH

DASH MPD 和分段请求遵循 HLS 相同规则。Representation 切换由 FFmpeg 或后续媒体策略决定，所有网络子请求都交回 NetworkService。首版不提供 DRM License 服务。

### 10.4 IByteStream

```cpp
struct ReadResult {
    size_t bytes;
    ReadStatus status;
};

class IByteStream {
public:
    virtual ~IByteStream() = default;
    virtual Result<ReadResult> read(MutableByteView) = 0;
    virtual Result<SeekResult> seek(SeekTarget) = 0;
    virtual StreamCapabilities capabilities() const = 0;
    virtual Status cancel() = 0;
};
```

`read` 不返回超出调用方缓冲区的字节。短读不等于 EOF。遇到暂时无数据时返回 WouldBlock 或等待由 AudioRuntime 的读取策略决定。终态错误必须携带稳定 NetworkErrorCode。

## 11. 账号过期和播放恢复

播放读取收到 401、403 或明确的凭证过期信号时，NetworkService 返回 CredentialExpired。SourceManager 可以按 AccountService 能力发起一次受限刷新，再重新解析来源。

刷新失败、刷新超过 operation deadline 或用户需要重新授权时，播放状态进入 Failed 或 Paused，并向 UI 提供登录操作。NetworkService 不自动打开登录界面，不自动提交密码和验证码。

刷新成功会递增 authEpoch。旧 streamRef、旧 CredentialLease、旧私有缓存分区和旧分段请求全部失效。SourceManager 必须使用新 authEpoch 重新解析。

## 12. 诊断和指标

NetworkService 至少记录以下结构化指标：

- DNS、连接、TLS、首字节和完整请求耗时
- 重定向次数和拒绝原因
- 响应状态分布
- Provider、Account、Host 和 RequestPurpose 的限流次数
- 缓存命中、未命中和失效次数
- 流读取吞吐、Range 请求次数、分段失败次数
- streamRef 创建、打开、过期和拒绝次数
- CredentialExpired、OutcomeUnknown 和取消次数

日志和诊断包只保留脱敏 URL 摘要、域名、状态码和错误类别。完整查询参数、认证头、Cookie、签名 URL 和媒体字节不进入诊断包。

## 13. 契约验收

| ID | 场景 | 必须观察到 |
|---|---|---|
| NET-01 | Manifest 外域名、HTTP、私有 IP、DNS rebinding 和非法端口 | 请求在连接前被拒绝，错误类别稳定 |
| NET-02 | TLS 错误、系统代理认证和代理不可用 | 证书校验有效，代理凭证不进入 JS 和日志 |
| NET-03 | 同站点和跨站点重定向 | 每跳重新校验，跨站点不携带旧认证头 |
| NET-04 | SafeRead 遇到 429、503 和连接断开 | 在剩余预算内退避重试，Retry-After 生效 |
| NET-05 | 短信提交或登录交换后连接断开 | 服务端计数为 1，宿主返回 OutcomeUnknown |
| NET-06 | 账号 A/B 访问相同路径的私有内容 | Cookie、缓存和 authEpoch 完全隔离 |
| NET-07 | streamRef 跨 session、generation、authEpoch 使用 | 打开被拒绝，SourceManager 重新解析 |
| NET-08 | 普通文件 Range seek、HLS 分段和 DASH 分段 | 子请求沿用安全策略，取消和 deadline 正确传播 |
| NET-09 | 媒体 URL 过期和凭证刷新成功 | 旧引用失效，新 authEpoch 重新解析并建立流 |
| NET-10 | 分段、Range 或代理请求连续失败 | NetworkService 返回稳定错误，AudioRuntime 不绕过网络层 |
