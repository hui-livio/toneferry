export module ToneFerry.Core.Domain:Identity;

import std;

export namespace tone_ferry::core::domain
{

/**
 * @brief Platform-independent 128-bit UUID value stored in standard UUID byte order.
 * zh_CN: 平台无关的 128 位 UUID 值，按标准字节顺序存储。
 */
class Uuid
{
public:
    static constexpr std::size_t kByteCount = 16;
    using Bytes                             = std::array<std::uint8_t, kByteCount>;

    /**
     * @brief Constructs from raw bytes without validating the version or variant.
     * zh_CN: 从原始字节构造，不校验版本或变体。
     */
    constexpr explicit Uuid(Bytes bytes) noexcept : bytes_(bytes)
    {
    }

    /**
     * @brief Parses canonical hyphenated text in either hex case; returns empty for malformed input.
     * zh_CN: 解析带连字符的标准格式，接受大小写；格式错误返回空值。
     */
    [[nodiscard]] static std::optional<Uuid> parse(std::string_view text) noexcept;
    /**
     * en: Probe both generators before starting workers. False means startup must stop. A retry is safe.
     * zh_CN: 启动工作线程前探测两种生成器。返回 false 时应停止启动，可安全重试。
     */
    [[nodiscard]] static bool initialize_generation() noexcept;
    /**
     * en: Generate a random v4 on any thread. Backend initialization errors propagate.
     * zh_CN: 任意线程可生成随机 v4，后端初始化失败时传播异常。
     */
    [[nodiscard]] static Uuid random_v4();
    /**
     * en: Generate v7 with Unix milliseconds on any thread. Same-millisecond order is unspecified.
     *     Initialization errors propagate.
     * zh_CN: 任意线程可生成含 Unix 毫秒时间戳的 UUID v7；不保证同一毫秒内严格递增。初始化失败时传播异常。
     */
    [[nodiscard]] static Uuid time_v7();
    /**
     * @brief Returns canonical lowercase, hyphenated text for storage and transport.
     * zh_CN: 输出小写、带连字符的标准文本，用于持久化和协议传输。
     */
    [[nodiscard]] std::string to_string() const;

    /**
     * @brief Returns a byte copy without exposing any platform-specific UUID layout.
     * zh_CN: 返回原始字节的副本，不暴露平台 UUID 结构体布局。
     */
    [[nodiscard]] constexpr Bytes bytes() const noexcept
    {
        return bytes_;
    }

    constexpr bool operator==(const Uuid&) const noexcept = default;

private:
    Bytes bytes_;
};

/**
 * @brief Tags IDs that share a representation so identifiers from different domains cannot be mixed.
 * zh_CN: 用标签区分底层表示相同的 ID，避免误传不同领域的标识。
 */
template <typename Tag, typename Value> class StrongId
{
public:
    constexpr explicit StrongId(Value value) : value_(std::move(value))
    {
    }

    /**
     * @brief Lvalues borrow the stored value; rvalues return by value to avoid dangling references.
     * zh_CN: 左值借用内部值，右值按值返回以避免悬挂引用。
     */
    [[nodiscard]] constexpr const Value& value() const& noexcept
    {
        return value_;
    }

    [[nodiscard]] constexpr Value value() &&
    {
        return std::move(value_);
    }

    [[nodiscard]] constexpr Value value() const&&
    {
        return value_;
    }

    constexpr bool operator==(const StrongId&) const = default;

private:
    Value value_;
};

/**
 * @brief Defines strongly typed identifier aliases.
 * zh_CN: 实体和操作 ID 使用 UUID；Provider 和插件 ID 使用约定的字符串标识。
 */
using AppInstanceId     = StrongId<struct AppInstanceIdTag, Uuid>;
using OperationId       = StrongId<struct OperationIdTag, Uuid>;
using PlaybackSessionId = StrongId<struct PlaybackSessionIdTag, Uuid>;
using TrackId           = StrongId<struct TrackIdTag, Uuid>;
using SourceId          = StrongId<struct SourceIdTag, Uuid>;
using QueueItemId       = StrongId<struct QueueItemIdTag, Uuid>;
using ProviderId        = StrongId<struct ProviderIdTag, std::string>;
using AccountId         = StrongId<struct AccountIdTag, Uuid>;
using PluginId          = StrongId<struct PluginIdTag, std::string>;
using AuthSessionId     = StrongId<struct AuthSessionIdTag, Uuid>;
using LocalAssetId      = StrongId<struct LocalAssetIdTag, Uuid>;
using EventId           = StrongId<struct EventIdTag, Uuid>;

/**
 * @brief An external track ID is scoped to its provider; equality compares both parts.
 * zh_CN: 外部曲目 ID 只在对应 Provider 内有意义，必须组合比较。
 */
struct ExternalTrackKey
{
    ProviderId  provider_;
    std::string stableId_;

    bool operator==(const ExternalTrackKey&) const = default;
};

/**
 * @brief Revision within a single aggregate.
 * zh_CN: 单个聚合内的修订号。
 */
using AggregateRevision = std::uint64_t;
/**
 * @brief Event sequence within the current process.
 * zh_CN: 当前进程内的事件序号。
 */
using AppEventSequence = std::uint64_t;
/**
 * @brief Distinguishes a playback attempt from stale callbacks.
 * zh_CN: 区分当前播放尝试和旧回调。
 */
using PlaybackGeneration = std::uint64_t;
/**
 * @brief Snapshot revision number.
 * zh_CN: 快照修订号。
 */
using SnapshotRevision = std::uint64_t;

} /* namespace tone_ferry::core::domain */
