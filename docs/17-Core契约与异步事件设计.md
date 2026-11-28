# Core 契约与异步事件设计

**版本：** V1.4 Arch Linux 基线补充  
**模块顺序：** 01 号模块  
**依赖：** 03、04、05、06、11、12、16  
**目标：** 冻结 Core、Application Service、Provider Host、AudioRuntime、Repository 和 UI 之间共用的数据、错误、取消和事件规则。

## 1. 设计范围

本模块定义跨线程、跨服务和跨进程适配器使用的契约。播放、搜索、账号、插件、持久化和 UI 可以拥有自己的内部实现，但对外交换的数据必须遵循本文件。

本模块不定义 FFmpeg、QuickJS、SQLite、libhv 或 Qt 类型。基础设施通过项目 DTO 和抽象接口接入 Core。

## 2. 冻结决策

| 主题 | 决策 |
|---|---|
| ID | 持久化实体使用 UUID。一次性操作、会话和引用使用独立 UUID。外部平台稳定 ID 永远与 ProviderId 成对使用 |
| 时间 | deadline 和超时使用单调时钟。展示时间、日志时间和有效期使用 UTC wall clock |
| 事件 | 状态先提交，再发布事件。每个聚合有独立 revision。事件缺失时通过完整快照恢复 |
| 取消 | CancellationToken 可重复调用。取消传播到网络、插件、解码和音频管线。取消后的迟到结果不能改变状态 |
| 代次 | PlaybackGeneration 绑定一次播放尝试。切歌、换源、重新解析和设备重建都会使旧代次失效 |
| 错误 | UI 根据稳定 ErrorCode 和 messageKey 展示文案，不解析自由文本。敏感信息只能放在内部诊断字段 |
| 线程 | 跨线程只传值对象或不可变对象。禁止把 QWidget、JS 值、数据库句柄、FFmpeg 上下文和 PCM 指针放入 DTO |
| 结果 | 每个异步操作只产生一次终态。终态之后的回调只能被记录和丢弃 |

## 3. 标识类型

### 3.1 内部标识

下列标识均为不可变的强类型包装，不在业务接口中直接使用裸字符串。

```cpp
struct AppInstanceId { Uuid value; };
struct OperationId { Uuid value; };
struct PlaybackSessionId { Uuid value; };
struct TrackId { Uuid value; };
struct SourceId { Uuid value; };
struct QueueItemId { Uuid value; };
struct ProviderId { std::string value; };
struct AccountId { Uuid value; };
struct PluginId { std::string value; };
struct AuthSessionId { Uuid value; };
struct LocalAssetId { Uuid value; };
```

UUID 使用标准 128 位表示，序列化为小写、带连字符的文本。持久化实体在首次创建时生成 UUID，复制、重启和迁移都保留原值。

### 3.2 外部平台标识

外部平台稳定 ID 不能单独作为全局歌曲 ID。统一表示为：

```cpp
struct ExternalTrackKey {
    ProviderId provider;
    std::string stableId;
};
```

Provider 更换账号不会改变平台稳定 ID。账号影响可见权限和播放能力，不能改变 `ExternalTrackKey` 的归属。

### 3.3 事件标识和版本

```cpp
struct EventId { Uuid value; };
using AggregateRevision = uint64_t;
using AppEventSequence = uint64_t;
using PlaybackGeneration = uint64_t;
using SnapshotRevision = uint64_t;
```

`AggregateRevision` 只在对应聚合内递增。`AppEventSequence` 在一次进程运行期间递增，用于诊断和事件间排序。重启后 `AppEventSequence` 从 1 重新开始，不能用于跨进程去重。

## 4. 时间、取消和操作上下文

### 4.1 OperationContext

所有可能等待网络、插件、数据库、解码器或设备的操作都必须携带上下文。

```cpp
struct OperationContext {
    OperationId operationId;
    std::optional<OperationId> parentOperationId;
    std::optional<PlaybackSessionId> playbackSessionId;
    std::optional<PlaybackGeneration> playbackGeneration;
    SteadyTimePoint deadline;
    CancellationToken cancellation;
    RetryBudget retryBudget;
    std::optional<ProviderId> provider;
    std::optional<AccountId> account;
    uint64_t authEpoch = 0;
};
```

`deadline` 使用进程单调时钟。系统时间调整、休眠和时区变化不能延长或缩短已创建的 deadline。需要向用户展示时长时另行转换为 wall clock 或剩余毫秒。

### 4.2 取消规则

- `CancellationToken::cancel()` 是幂等操作。
- 父操作取消时，子操作必须收到取消信号。
- 收到取消信号后，组件不得再创建新的网络请求、JS 调用、解码任务或音频写入。
- 已经交给外部系统的不可逆操作不能伪造取消成功，必须返回 `OutcomeUnknown` 或平台明确的取消结果。
- 组件可以延迟释放资源，但不得在取消后继续发布成功状态。
- 取消和 deadline 到达都必须产生一个终态事件，除非操作在此前已经完成。

### 4.3 重试预算

```cpp
struct RetryBudget {
    uint32_t attemptsRemaining;
    uint32_t redirectsRemaining;
    SteadyDuration backoffRemaining;
};
```

重试预算属于整个操作上下文。重新解析、换源和网络重试共同消耗预算。子操作不能重置父操作的 deadline 或尝试次数。

## 5. Core 数据契约

### 5.1 音乐实体

```cpp
struct ArtistRef {
    std::string displayName;
    std::optional<std::string> externalId;
};

struct AlbumInfo {
    std::string title;
    std::optional<std::string> externalId;
    std::optional<uint32_t> discNumber;
    std::optional<uint32_t> trackNumber;
};

struct TrackIdentity {
    TrackId id;
    std::optional<ExternalTrackKey> external;
    std::optional<std::string> isrc;
};

struct UnifiedTrack {
    TrackIdentity identity;
    std::string title;
    std::vector<ArtistRef> artists;
    std::optional<AlbumInfo> album;
    std::optional<uint32_t> durationMs;
    std::optional<std::string> coverArtRef;
    std::optional<std::string> lyricsRef;
    VersionEvidence version;
};
```

`UnifiedTrack` 表示应用内部的歌曲实体。它不包含临时播放 URL、Cookie、Token、文件路径和 JS 值。封面与歌词使用可重新解析的引用或缓存键。

### 5.2 来源候选

```cpp
enum class SourceAvailability {
    Unknown,
    Available,
    LoginRequired,
    PermissionDenied,
    TemporarilyUnavailable,
    Disabled,
};

struct TrackSource {
    SourceId id;
    TrackId track;
    ProviderId provider;
    std::optional<AccountId> account;
    std::string stableId;
    MatchEvidence match;
    Quality quality;
    SourceCapabilities capabilities;
    SourceAvailability availability;
    AggregateRevision revision;
};
```

`SourceId` 只标识一次候选记录。Provider 重新返回相同歌曲时可以复用稳定的候选键，也可以创建新候选并保留来源版本信息。`SourceManager` 不使用裸 URL 作为候选身份。

### 5.3 搜索结果

```cpp
struct SearchRequest {
    std::string query;
    uint32_t limit;
    std::optional<std::string> continuation;
    std::vector<ProviderId> providers;
};

struct ProviderSearchStatus {
    ProviderId provider;
    SearchStage stage;
    std::optional<ServiceError> error;
    bool complete;
};

struct SearchResultPage {
    OperationId operation;
    std::string query;
    std::vector<UnifiedTrack> tracks;
    std::vector<TrackSource> sources;
    std::vector<ProviderSearchStatus> providers;
    std::optional<std::string> continuation;
    bool complete;
    AggregateRevision revision;
};
```

搜索允许增量返回。相同 `operationId` 的结果按 `revision` 递增。新搜索启动后，旧搜索的结果只能作为诊断信息，不能覆盖当前搜索状态。

### 5.4 播放解析

```cpp
enum class PlaybackLocatorKind {
    RemoteStream,
    LocalAsset,
};

struct RemotePlayback {
    PlaybackLocatorKind kind = PlaybackLocatorKind::RemoteStream;
    SourceId source;
    ProviderId provider;
    std::optional<AccountId> account;
    std::string streamRef;
    StreamProtocol protocol;
    SeekPolicy seek;
    UtcTimePoint expiresAt;
};

struct LocalPlayback {
    PlaybackLocatorKind kind = PlaybackLocatorKind::LocalAsset;
    SourceId source;
    LocalAssetId asset;
    std::string playbackRef;
    SeekPolicy seek;
};

struct PlaybackResolution {
    OperationId operation;
    PlaybackSessionId session;
    PlaybackGeneration generation;
    TrackSource source;
    std::variant<RemotePlayback, LocalPlayback> locator;
    std::optional<AudioFormat> formatHint;
    uint32_t confidence;
};
```

远程播放描述使用宿主生成的 `streamRef`。插件不能把任意 URL、Authorization、Cookie 或签名头作为播放描述交给 AudioRuntime。NetworkService 根据 `streamRef` 查找并重新验证绑定的 Provider、账号、域名、权限和代次。

### 5.5 队列和播放快照

```cpp
struct QueueItem {
    QueueItemId id;
    TrackId track;
    std::optional<SourceId> selectedSource;
    QueueOrigin origin;
    uint64_t position;
    bool unavailable;
};

struct QueueSnapshot {
    AggregateRevision revision;
    std::vector<QueueItem> items;
    std::optional<QueueItemId> current;
    RepeatMode repeat;
    bool shuffle;
};

enum class PlaybackState {
    Idle,
    Resolving,
    Buffering,
    Playing,
    Paused,
    Seeking,
    Switching,
    Ended,
    Failed,
    Stopped,
};

struct PlaybackSnapshot {
    AggregateRevision revision;
    PlaybackSessionId session;
    PlaybackGeneration generation;
    PlaybackState state;
    std::optional<QueueItemId> currentItem;
    std::optional<TrackId> track;
    std::optional<SourceId> source;
    uint32_t positionMs;
    std::optional<uint32_t> durationMs;
    uint32_t bufferedMs;
    float volume;
    bool canSeek;
    bool userInitiated;
    std::optional<ServiceError> error;
};
```

播放位置由 AudioRuntime 的单调播放时钟产生。UI、MPRIS 和歌词都读取同一份 `PlaybackSnapshot`。暂停时位置冻结，缓冲时位置保持最后一个已确认的可听位置，seek 期间使用目标位置并标记 `Seeking`。

## 6. 错误模型

### 6.1 稳定错误码

```cpp
enum class ErrorCode {
    InvalidArgument,
    NotFound,
    Cancelled,
    DeadlineExceeded,
    Busy,
    Unsupported,
    Unauthorized,
    Forbidden,
    NetworkUnavailable,
    RateLimited,
    ProviderUnavailable,
    ResolveFailed,
    StreamOpenFailed,
    DecodeFailed,
    AudioDeviceUnavailable,
    StorageFailure,
    PluginFailure,
    IntegrityFailure,
    CredentialExpired,
    ReauthRequired,
    CredentialStoreUnavailable,
    AuthMethodUnsupported,
    AuthActionExpired,
    AuthInputInvalid,
    AuthProviderUnavailable,
    OutcomeUnknown,
    Internal,
};

struct ServiceError {
    ErrorCode code;
    std::string messageKey;
    bool retryable;
    bool userActionRequired;
    std::optional<ProviderId> provider;
    std::optional<SourceId> source;
    std::optional<OperationId> operation;
    std::map<std::string, std::string> safeDetails;
};
```

`messageKey` 是本地化键，例如 `playback.source_login_required`。`safeDetails` 只能包含经过白名单验证的字段。URL 查询、请求头、Token、Cookie、验证码、文件完整路径和插件原始异常不能进入 DTO。

### 6.2 错误终态规则

- `Cancelled` 表示本地取消已经生效。
- `DeadlineExceeded` 表示操作预算耗尽。
- `OutcomeUnknown` 只用于请求可能已经被外部系统接受，但本地无法确认结果的场景。
- `ProviderUnavailable` 表示 Provider 暂时不可用，允许 SourceManager 选择其他已确认候选。
- `ResolveFailed` 表示当前来源解析失败，是否换源由 SourceManager 决定。
- `DecodeFailed` 表示已打开的字节流无法被解码器确认，不能把它等同于 URL 解析失败。
- `AudioDeviceUnavailable` 表示输出设备状态改变，播放队列和当前项仍然保留。

## 7. 事件和快照

### 7.1 事件封装

```cpp
struct EventEnvelope {
    EventId id;
    AppInstanceId appInstance;
    AppEventSequence sequence;
    std::string aggregateType;
    Uuid aggregateId;
    AggregateRevision revision;
    UtcTimePoint occurredAt;
    std::variant<
        PlaybackChanged,
        QueueChanged,
        SearchPageUpdated,
        ProviderStatusChanged,
        AuthStateChanged,
        PluginStateChanged,
        DeviceStateChanged,
        OperationFinished,
        DiagnosticNotice
    > payload;
};
```

事件发布顺序必须满足以下规则：

1. 命令在对应执行域完成状态校验和状态修改。
2. 持久化要求完成后，聚合 revision 加一。
3. 生成 `EventEnvelope` 并写入有界事件缓冲。
4. 向订阅者投递事件。
5. 订阅者发现 revision 跳号时重新请求完整快照。

事件缓冲只用于短暂重放和诊断。快照是恢复状态的唯一来源。订阅者按 `aggregateType + aggregateId + revision` 去重，不能按到达时间覆盖较新的状态。

### 7.2 Application Service 订阅接口

```cpp
struct EventCursor {
    AppInstanceId appInstance;
    AppEventSequence afterSequence;
};

class ICoreEventStream {
public:
    virtual ~ICoreEventStream() = default;
    virtual SubscriptionId subscribe(EventFilter, EventCursor, EventHandler) = 0;
    virtual void unsubscribe(SubscriptionId) = 0;
    virtual SnapshotBundle snapshot(SnapshotRequest) const = 0;
};
```

事件处理器不能直接修改 Core 状态。需要改变状态时，必须提交新的 Command。事件回调默认投递到订阅者指定的执行器，UI 事件回调回到 UI 线程，MPRIS 事件回调回到平台适配器线程。

## 8. 命令和执行域

### 8.1 命令规则

命令必须包含 `commandId`、目标聚合、`OperationContext` 和不可变参数。修改型命令支持幂等键，重复提交时返回首次操作的结果或当前快照。

```cpp
struct CommandMetadata {
    OperationId operation;
    std::optional<std::string> idempotencyKey;
    UtcTimePoint submittedAt;
};
```

### 8.2 执行域

| 执行域 | 串行键 | 规则 |
|---|---|---|
| Player | PlaybackSessionId | 播放命令、切歌、seek、设备恢复串行化 |
| Queue | QueueSnapshot | 队列修改按 revision 检查，冲突时重新读取快照 |
| Search | OperationId | 同一搜索操作按页顺序发布，不同搜索可以并发 |
| Plugin | PluginId | 一个插件 Context 内串行执行，跨插件可以并发 |
| Auth | AuthSessionId | 同一登录会话串行，账号刷新按 AccountId 合并 |
| Repository | DatabaseService | 事务在数据库执行域内完成，不跨越网络、JS 和 UI 回调 |

## 9. 代次和迟到结果

播放相关结果必须携带 `PlaybackSessionId` 和 `PlaybackGeneration`。以下事件会创建新代次：

- 播放新的队列项
- 手动切换来源
- 用户 seek
- 自动回退到新来源
- URL 过期后的重新解析
- 输出设备重建并重新绑定播放管线

Core 只接受同时满足以下条件的异步结果：

```text
session == currentSession
generation == currentGeneration
operation 未取消
deadline 尚未过期
```

不满足条件的结果必须释放其资源并记录丢弃原因。它不能写入播放状态、AudioRingBuffer、缓存或队列。

## 10. 快照一致性

`PlaybackSnapshot`、`QueueSnapshot`、`SearchResultPage` 和各类 ViewState 都是不可变值。读取多个快照时，调用方可以要求同一 `SnapshotRevision`，若 revision 不一致则重新读取。

跨服务返回的引用不能指向可变对象。需要大对象时使用受控句柄，例如 `coverArtRef`、`lyricsRef`、`streamRef` 和 `playbackRef`。句柄必须绑定 Provider、账号、会话或权限代次，并在过期、注销、停用或切歌时失效。

## 11. 与现有模块的关系

- 04 使用本文件的 `TrackSource`、`PlaybackResolution`、`PlaybackSnapshot` 和 `ServiceError`。
- 05 使用 `MatchEvidence`、`SourceAvailability`、`SearchResultPage` 和 `PlaybackGeneration`。
- 06 使用 `OperationContext`、`ServiceError`、`PluginStateChanged` 和 `PluginId`。
- 11 使用 `RetryBudget`、`OutcomeUnknown`、`streamRef` 和 `authEpoch`。
- 12 持久化 `TrackId`、`QueueItemId`、`AccountId`、`PluginId` 和各聚合 revision，不持久化临时播放描述。
- 16 使用 `AuthSessionId`、`OperationId`、`AccountId` 和 `OutcomeUnknown`。

## 12. 契约验收

| ID | 场景 | 必须观察到 |
|---|---|---|
| CORE-ID-01 | 重启后读取队列、收藏和账号摘要 | 持久化实体 ID 保持不变，临时操作 ID 不被恢复 |
| CORE-CANCEL-01 | 父操作取消时同时存在网络、插件和解码子任务 | 所有子任务收到取消，取消后不再发布成功状态 |
| CORE-DEADLINE-01 | 网络重试和 Provider 重解析共同消耗预算 | 子操作不重置 deadline，预算耗尽后只产生一个终态 |
| CORE-GEN-01 | 切歌后延迟投递旧来源的 URL、PCM 和错误 | 旧代次结果全部丢弃，新代次状态和音频不受影响 |
| CORE-EVENT-01 | 订阅者丢失一个事件后继续收到后续事件 | 检测到 revision 跳号并通过快照恢复，不以旧事件覆盖新状态 |
| CORE-ERROR-01 | Provider 返回异常、网络超时、解码失败和设备断开 | ErrorCode、messageKey、重试建议和用户操作保持可区分 |
| CORE-SNAPSHOT-01 | UI、MPRIS 和诊断工具同时读取播放状态 | 三者使用同一 revision 的快照，不出现位置和状态互相矛盾 |
