#ifndef TONEFERRY_CORE_DOMAIN_IDENTITY_HPP
#define TONEFERRY_CORE_DOMAIN_IDENTITY_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace toneferry::core::domain {

/// 平台无关的 128 位 UUID 值，按标准字节顺序存储。
/// Platform-independent 128-bit UUID value stored in standard UUID byte order.
class Uuid {
public:
    static constexpr std::size_t byteCount = 16;
    using Bytes                            = std::array<std::uint8_t, byteCount>;

    /// 从原始字节构造，不校验版本或变体。
    /// Constructs from raw bytes without validating the version or variant.
    constexpr explicit Uuid(Bytes bytes) noexcept : bytes_(bytes) {}

    /// 解析带连字符的标准格式，接受大小写；格式错误返回空值。
    /// Parses canonical hyphenated text in either hex case; returns empty for malformed input.
    [[nodiscard]] static std::optional<Uuid> parse(std::string_view text) noexcept;
    /// 由选定后端生成随机 UUID v4。
    /// Generates a random UUID v4 through the selected backend.
    [[nodiscard]] static Uuid randomV4() noexcept;
    /// 生成含 Unix 毫秒时间戳的 UUID v7；不保证同一毫秒内严格递增。
    /// Generates a UUID v7 with a Unix millisecond timestamp; no strict order within a millisecond.
    [[nodiscard]] static Uuid timeV7() noexcept;
    /// 输出小写、带连字符的标准文本，用于持久化和协议传输。
    /// Returns canonical lowercase, hyphenated text for storage and transport.
    [[nodiscard]] std::string toString() const;
    /// 返回原始字节的副本，不暴露平台 UUID 结构体布局。
    /// Returns a byte copy without exposing any platform-specific UUID layout.
    [[nodiscard]] constexpr Bytes bytes() const noexcept { return bytes_; }
    constexpr bool operator==(const Uuid&) const noexcept = default;

private:
    Bytes bytes_;
};

/// 用标签区分底层表示相同的 ID，避免误传不同领域的标识。
/// Tags IDs that share a representation so identifiers from different domains cannot be mixed.
template <typename Tag, typename Value> class StrongId {
public:
    constexpr explicit StrongId(Value value) : value_(std::move(value)) {}

    /// 左值借用内部值，右值按值返回以避免悬挂引用。
    /// Lvalues borrow the stored value; rvalues return by value to avoid dangling references.
    [[nodiscard]] constexpr const Value& value() const& noexcept { return value_; }
    [[nodiscard]] constexpr Value value() && { return std::move(value_); }
    [[nodiscard]] constexpr Value value() const&& { return value_; }
    constexpr bool operator==(const StrongId&) const = default;

private:
    Value value_;
};

// 实体和操作 ID 使用 UUID；Provider 和插件 ID 使用约定的字符串标识。
// Entity and operation IDs use UUIDs; provider and plugin IDs use their own string identifiers.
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

/// 外部曲目 ID 只在对应 Provider 内有意义，必须组合比较。
/// An external track ID is scoped to its provider; equality compares both parts.
struct ExternalTrackKey {
    ProviderId  provider;
    std::string stableId;

    bool operator==(const ExternalTrackKey&) const = default;
};

/// 单个聚合内的修订号。 / Revision within a single aggregate.
using AggregateRevision = std::uint64_t;
/// 当前进程内的事件序号。 / Event sequence within the current process.
using AppEventSequence = std::uint64_t;
/// 区分当前播放尝试和旧回调。 / Distinguishes a playback attempt from stale callbacks.
using PlaybackGeneration = std::uint64_t;
/// 快照修订号。 / Snapshot revision number.
using SnapshotRevision = std::uint64_t;

}  // namespace toneferry::core::domain

#endif  // TONEFERRY_CORE_DOMAIN_IDENTITY_HPP
