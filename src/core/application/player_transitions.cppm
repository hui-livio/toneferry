module ToneFerry.Core.Application:PlayerTransitions;

import :PlayerContract;
import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::application
{
namespace player_detail
{

template <typename Id> std::optional<Id> try_player_id() noexcept
{
    try
    {
        return Id{domain::Uuid::random_v4()};
    }
    catch (...)
    {
        return std::nullopt;
    }
}

PlayerResult id_failure(const PlaybackSnapshot& snapshot)
{
    return std::unexpected(PlayerError{
        .error_    = domain::ServiceError{.code_        = domain::ErrorCode::Internal,
                                          .messageKey_  = "player.id_unavailable",
                                          .safeDetails_ = {}},
        .snapshot_ = snapshot,
    });
}

PlayerResult invalid_state(const PlaybackSnapshot& snapshot, const char* messageKey)
{
    return std::unexpected(PlayerError{
        .error_    = domain::ServiceError{.code_        = domain::ErrorCode::InvalidState,
                                          .messageKey_  = messageKey,
                                          .safeDetails_ = {}},
        .snapshot_ = snapshot,
    });
}

PlayerResult invalid_argument(const PlaybackSnapshot& snapshot, const char* messageKey)
{
    return std::unexpected(PlayerError{
        .error_    = domain::ServiceError{.code_        = domain::ErrorCode::InvalidArgument,
                                          .messageKey_  = messageKey,
                                          .safeDetails_ = {}},
        .snapshot_ = snapshot,
    });
}

bool matches_attempt(const PlaybackSnapshot& snapshot, const PlaybackEventContext& context) noexcept
{
    return snapshot.state_ != PlaybackState::Ended && snapshot.state_ != PlaybackState::Failed && snapshot.operation_ &&
           context.operation_ && *snapshot.operation_ == *context.operation_ && snapshot.session_ &&
           *snapshot.session_ == context.session_ && snapshot.generation_ == context.generation_;
}

bool active_context(const PlaybackEventContext& context, domain::SteadyTimePoint now) noexcept
{
    return !context.cancellation_.is_cancelled() && now < context.deadline_;
}

bool same_start(const PlaybackStarted& a, const PlaybackStarted& b) noexcept
{
    return a.reference() == b.reference() && a.startPositionMs_ == b.startPositionMs_ && a.source_ == b.source_;
}

std::uint32_t clamp_to_duration(std::uint32_t positionMs, std::optional<std::uint32_t> durationMs) noexcept
{
    return durationMs ? std::min(positionMs, *durationMs) : positionMs;
}

bool valid_edition(const PlaybackSource& source) noexcept
{
    return !source.edition_.previewEndMs_ ||
           (source.edition_.extent_ == domain::MediaExtent::Preview && *source.edition_.previewEndMs_ != 0);
}

bool playable_edition(const PlaybackSource& source) noexcept
{
    /* ID-only legacy receipts may lack coverage metadata. A structured choice is not a legacy asset. */
    return valid_edition(source) &&
           (source.edition_.extent_ == domain::MediaExtent::FullTrack ||
            source.edition_.extent_ == domain::MediaExtent::Preview || source.edition_ == domain::MediaEdition{});
}

std::optional<PlaybackSource> legacy_identity(const std::optional<PlaybackSource>& hint) noexcept
{
    if (!hint || hint->edition_ != domain::MediaEdition{})
        return std::nullopt;
    /* No binding on the event: preserve routing/capability only, never a catalogue quality claim. */
    return PlaybackSource{hint->id_, hint->seekable_};
}

bool whole_timeline(const PlaybackSource& source, bool legacyWholeAssetsVerified) noexcept
{
    return source.edition_.extent_ == domain::MediaExtent::FullTrack ||
           (legacyWholeAssetsVerified && source.edition_ == domain::MediaEdition{} &&
            source.quality_ == domain::MediaQuality::Unknown);
}

/* Across process boundaries require a reproducible content/clip version, not just a source or quality tier. */
bool persistable_position(const domain::MediaEdition& edition, std::uint32_t ms) noexcept
{
    if (!ms || !edition.version_)
        return false;
    if (edition.extent_ == domain::MediaExtent::FullTrack)
        return !edition.previewEndMs_;
    return edition.extent_ == domain::MediaExtent::Preview && edition.previewEndMs_ && ms <= *edition.previewEndMs_;
}

bool valid_checkpoint_for(const SavedPlaybackPosition& saved, const PlaybackItem& item) noexcept
{
    return saved.item_ == item.queueItem_ && saved.track_ == item.track_ &&
           persistable_position(saved.edition_, saved.positionMs_);
}

std::optional<std::uint32_t> duration_hint(const PlaybackItem&                  item,
                                           const std::optional<PlaybackSource>& source) noexcept
{
    return source && source->edition_.extent_ == domain::MediaExtent::Preview ? source->edition_.previewEndMs_
                                                                              : item.durationMs_;
}

bool is_preparing(PlaybackState state) noexcept
{
    return state == PlaybackState::Resolving || state == PlaybackState::Buffering || state == PlaybackState::Seeking ||
           state == PlaybackState::Switching;
}

bool is_active_state(PlaybackState state) noexcept
{
    return is_preparing(state) || state == PlaybackState::Playing || state == PlaybackState::Paused;
}

bool authorized(const PendingSourceSwitch& pending, const SourceSwitchPermit& permit,
                domain::SteadyTimePoint at) noexcept
{
    return pending.verified_ && pending.verified_->permit_ == permit && at >= pending.verified_->issuedAt_;
}

bool valid_output_clock(const audio::AudioClockSnapshot& clock, const PlaybackSnapshot& snapshot,
                        domain::SteadyTimePoint now) noexcept
{
    return clock.session_ == snapshot.session_ && clock.generation_ == snapshot.generation_ && clock.sampleRate_ != 0 &&
           clock.sampledAt_ <= now && clock.confirmedPositionMs_ <= clock.sampledPositionMs_ &&
           clock.sampledPositionMs_ <= clock.positionMs_ && clock.lastExactFrames_ <= clock.renderedFrames_ &&
           (!clock.exactFrameCount_ || clock.sampledPositionMs_ == clock.confirmedPositionMs_) &&
           (!clock.precise_ || (clock.exactFrameCount_ && clock.positionMs_ == clock.confirmedPositionMs_));
}

bool covers_checkpoint(const audio::AudioClockSnapshot& clock, domain::SteadyTimePoint sampledAt,
                       std::uint32_t confirmedMs) noexcept
{
    return clock.sampledAt_ >= sampledAt && clock.confirmedPositionMs_ >= confirmedMs;
}

bool matches_window_rate(const audio::AudioClockSnapshot&                clock,
                         const std::optional<audio::PreviewFrameWindow>& window) noexcept
{
    return !window || clock.sampleRate_ == window->sample_rate();
}

} /* namespace player_detail */

} /* namespace tone_ferry::core::application */
