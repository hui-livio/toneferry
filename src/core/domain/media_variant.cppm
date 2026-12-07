export module ToneFerry.Core.Domain:MediaVariant;

import std;

import :Identity;

export namespace tone_ferry::core::domain
{

/** Host-interned, source-scoped keys; never derive these from a quality label or a signed URL. */
using VariantId      = StrongId<struct VariantIdTag, Uuid>;
using MediaVersionId = StrongId<struct MediaVersionTag, Uuid>;

enum class SourceAvailability : std::uint8_t
{
    Unknown,
    Available,
    LoginRequired,
    PermissionDenied,
    TemporarilyUnavailable,
    Disabled
};
enum class MediaExtent : std::uint8_t
{
    Unknown,
    FullTrack,
    Preview
};
enum class MediaQuality : std::uint8_t
{
    Unknown,
    Standard,
    High,
    Lossless
};

/** Distinguishes timelines within a source. Single immutable legacy assets may omit both keys. */
struct MediaEdition
{
    std::optional<VariantId>      variant_ = std::nullopt;
    MediaExtent                   extent_  = MediaExtent::Unknown;
    std::optional<MediaVersionId> version_ = std::nullopt;
    /* Preview positions are clip-relative. Set only for an authorized interval [0, end]. */
    std::optional<std::uint32_t> previewEndMs_ = std::nullopt;
    bool operator==(const MediaEdition&) const = default;
};

} /* namespace tone_ferry::core::domain */
