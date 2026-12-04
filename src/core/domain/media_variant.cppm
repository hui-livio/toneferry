export module toneferry.core.domain:media_variant;

import std;

import :identity;

export namespace toneferry::core::domain {

/** Host-interned, source-scoped keys; never derive these from a quality label or a signed URL. */
using VariantId      = StrongId<struct VariantIdTag, Uuid>;
using MediaVersionId = StrongId<struct MediaVersionTag, Uuid>;

enum class SourceAvailability : std::uint8_t {
    Unknown,
    Available,
    LoginRequired,
    PermissionDenied,
    TemporarilyUnavailable,
    Disabled
};
enum class MediaExtent : std::uint8_t { Unknown, FullTrack, Preview };
enum class MediaQuality : std::uint8_t { Unknown, Standard, High, Lossless };

/** Distinguishes timelines within a source. Single immutable legacy assets may omit both keys. */
struct MediaEdition {
    std::optional<VariantId>      variant = std::nullopt;
    MediaExtent                   extent  = MediaExtent::Unknown;
    std::optional<MediaVersionId> version = std::nullopt;
    /* Preview positions are clip-relative. Set only for an authorized interval [0, end]. */
    std::optional<std::uint32_t> previewEndMs  = std::nullopt;
    bool operator==(const MediaEdition&) const = default;
};

} /* namespace toneferry::core::domain */
