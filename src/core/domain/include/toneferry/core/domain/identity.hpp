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

class Uuid {
  public:
    static constexpr std::size_t byteCount = 16;
    using Bytes = std::array<std::uint8_t, byteCount>;

    constexpr explicit Uuid(Bytes bytes) noexcept : bytes_(bytes) {}

    [[nodiscard]] static std::optional<Uuid> parse(std::string_view text) noexcept;
    [[nodiscard]] static Uuid randomV4() noexcept;
    [[nodiscard]] static Uuid timeV7() noexcept;
    [[nodiscard]] std::string toString() const;
    [[nodiscard]] constexpr Bytes bytes() const noexcept { return bytes_; }
    constexpr bool operator==(const Uuid&) const noexcept = default;

  private:
    Bytes bytes_;
};

template <typename Tag, typename Value> class StrongId {
  public:
    constexpr explicit StrongId(Value value) : value_(std::move(value)) {}

    [[nodiscard]] constexpr const Value& value() const& noexcept { return value_; }
    [[nodiscard]] constexpr Value value() && { return std::move(value_); }
    [[nodiscard]] constexpr Value value() const&& { return value_; }
    constexpr bool operator==(const StrongId&) const = default;

  private:
    Value value_;
};

using AppInstanceId = StrongId<struct AppInstanceIdTag, Uuid>;
using OperationId = StrongId<struct OperationIdTag, Uuid>;
using PlaybackSessionId = StrongId<struct PlaybackSessionIdTag, Uuid>;
using TrackId = StrongId<struct TrackIdTag, Uuid>;
using SourceId = StrongId<struct SourceIdTag, Uuid>;
using QueueItemId = StrongId<struct QueueItemIdTag, Uuid>;
using ProviderId = StrongId<struct ProviderIdTag, std::string>;
using AccountId = StrongId<struct AccountIdTag, Uuid>;
using PluginId = StrongId<struct PluginIdTag, std::string>;
using AuthSessionId = StrongId<struct AuthSessionIdTag, Uuid>;
using LocalAssetId = StrongId<struct LocalAssetIdTag, Uuid>;
using EventId = StrongId<struct EventIdTag, Uuid>;

struct ExternalTrackKey {
    ProviderId provider;
    std::string stableId;

    bool operator==(const ExternalTrackKey&) const = default;
};

using AggregateRevision = std::uint64_t;
using AppEventSequence = std::uint64_t;
using PlaybackGeneration = std::uint64_t;
using SnapshotRevision = std::uint64_t;

} // namespace toneferry::core::domain

#endif // TONEFERRY_CORE_DOMAIN_IDENTITY_HPP
