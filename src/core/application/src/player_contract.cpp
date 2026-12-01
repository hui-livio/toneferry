#include "toneferry/core/application/player_contract.hpp"

#include <type_traits>
#include <utility>

namespace toneferry::core::application {
namespace {

domain::Result<PlaybackSnapshot> invalidState(const char* messageKey) {
    return std::unexpected(
        domain::ServiceError{.code = domain::ErrorCode::InvalidState, .messageKey = messageKey, .safeDetails = {}});
}

domain::Result<PlaybackSnapshot> invalidArgument(const char* messageKey) {
    return std::unexpected(
        domain::ServiceError{.code = domain::ErrorCode::InvalidArgument, .messageKey = messageKey, .safeDetails = {}});
}

bool isCurrent(const PlaybackSnapshot& snapshot, const PlaybackEventContext& context) noexcept {
    return snapshot.session && *snapshot.session == context.session && snapshot.generation == context.generation;
}

}  // namespace

domain::Result<PlaybackSnapshot> PlayerService::handle(const PlayerCommand& command) {
    return std::visit(
        [this](const auto& value) -> domain::Result<PlaybackSnapshot> {
            using Command = std::decay_t<decltype(value)>;

            if constexpr (std::is_same_v<Command, LoadCommand>) {
                if (value.item.durationMs && *value.item.durationMs == 0) {
                    return invalidArgument("player.invalid_duration");
                }
                item_ = value.item;
                snapshot_.session.reset();
                snapshot_.generation    = 0;
                snapshot_.currentItem   = value.item.queueItem;
                snapshot_.track         = value.item.track;
                snapshot_.durationMs    = value.item.durationMs;
                snapshot_.positionMs    = 0;
                snapshot_.bufferedMs    = 0;
                snapshot_.intent        = value.playImmediately ? PlaybackIntent::Play : PlaybackIntent::Pause;
                snapshot_.state         = value.playImmediately ? PlaybackState::Resolving : PlaybackState::Stopped;
                snapshot_.userInitiated = value.playImmediately;
                if (value.playImmediately) {
                    snapshot_.session    = domain::PlaybackSessionId{domain::Uuid::randomV4()};
                    snapshot_.generation = 1;
                }
                commitChange();
                return snapshot_;
            } else if constexpr (std::is_same_v<Command, PlayCommand>) {
                if (!item_) {
                    return invalidState("player.no_current_item");
                }
                snapshot_.intent        = PlaybackIntent::Play;
                snapshot_.userInitiated = true;
                if (snapshot_.state == PlaybackState::Paused || snapshot_.state == PlaybackState::Stopped) {
                    snapshot_.state   = PlaybackState::Resolving;
                    snapshot_.session = domain::PlaybackSessionId{domain::Uuid::randomV4()};
                    ++snapshot_.generation;
                } else if (snapshot_.state == PlaybackState::Playing || snapshot_.state == PlaybackState::Resolving ||
                           snapshot_.state == PlaybackState::Buffering) {
                    return snapshot_;
                } else {
                    return invalidState("player.play_invalid_state");
                }
                commitChange();
                return snapshot_;
            } else if constexpr (std::is_same_v<Command, PauseCommand>) {
                if (!item_) {
                    return invalidState("player.no_current_item");
                }
                if (snapshot_.state == PlaybackState::Playing) {
                    snapshot_.state         = PlaybackState::Paused;
                    snapshot_.intent        = PlaybackIntent::Pause;
                    snapshot_.userInitiated = true;
                    commitChange();
                    return snapshot_;
                }
                if (snapshot_.state == PlaybackState::Resolving || snapshot_.state == PlaybackState::Buffering ||
                    snapshot_.state == PlaybackState::Seeking || snapshot_.state == PlaybackState::Switching ||
                    snapshot_.state == PlaybackState::Paused) {
                    snapshot_.intent        = PlaybackIntent::Pause;
                    snapshot_.userInitiated = true;
                    commitChange();
                    return snapshot_;
                }
                return invalidState("player.pause_invalid_state");
            } else if constexpr (std::is_same_v<Command, ResumeCommand>) {
                if (!item_) {
                    return invalidState("player.no_current_item");
                }
                if (snapshot_.state != PlaybackState::Paused) {
                    return invalidState("player.resume_invalid_state");
                }
                snapshot_.intent        = PlaybackIntent::Play;
                snapshot_.userInitiated = true;
                snapshot_.state         = PlaybackState::Resolving;
                snapshot_.session       = domain::PlaybackSessionId{domain::Uuid::randomV4()};
                ++snapshot_.generation;
                commitChange();
                return snapshot_;
            } else if constexpr (std::is_same_v<Command, StopCommand>) {
                if (!item_) {
                    return invalidState("player.no_current_item");
                }
                snapshot_.state  = PlaybackState::Stopped;
                snapshot_.intent = PlaybackIntent::Pause;
                snapshot_.session.reset();
                snapshot_.positionMs    = 0;
                snapshot_.bufferedMs    = 0;
                snapshot_.userInitiated = true;
                commitChange();
                return snapshot_;
            } else if constexpr (std::is_same_v<Command, SeekCommand>) {
                if (!item_ || !snapshot_.durationMs) {
                    return invalidState("player.seek_unavailable");
                }
                if (value.positionMs > *snapshot_.durationMs) {
                    return invalidArgument("player.seek_out_of_range");
                }
                snapshot_.positionMs    = value.positionMs;
                snapshot_.state         = PlaybackState::Seeking;
                snapshot_.userInitiated = true;
                commitChange();
                return snapshot_;
            }
        },
        command);
}

domain::Result<PlaybackSnapshot> PlayerService::handle(const PlayerEvent& event) {
    return std::visit(
        [this](const auto& value) -> domain::Result<PlaybackSnapshot> {
            using Event = std::decay_t<decltype(value)>;

            if constexpr (std::is_same_v<Event, ResolutionStarted>) {
                if (!isCurrent(snapshot_, value.context)) {
                    return invalidState("player.stale_resolution");
                }
                snapshot_.state = PlaybackState::Resolving;
            } else if constexpr (std::is_same_v<Event, BufferingStarted>) {
                if (!isCurrent(snapshot_, value.context)) {
                    return invalidState("player.stale_buffering");
                }
                snapshot_.state = PlaybackState::Buffering;
            } else if constexpr (std::is_same_v<Event, PlaybackStarted>) {
                if (!isCurrent(snapshot_, value.context)) {
                    return invalidState("player.stale_started");
                }
                snapshot_.state =
                    snapshot_.intent == PlaybackIntent::Play ? PlaybackState::Playing : PlaybackState::Paused;
            } else if constexpr (std::is_same_v<Event, PlaybackPaused>) {
                if (!isCurrent(snapshot_, value.context)) {
                    return invalidState("player.stale_paused");
                }
                snapshot_.state  = PlaybackState::Paused;
                snapshot_.intent = PlaybackIntent::Pause;
            } else if constexpr (std::is_same_v<Event, PlaybackStopped>) {
                if (!isCurrent(snapshot_, value.context)) {
                    return invalidState("player.stale_stopped");
                }
                snapshot_.state  = PlaybackState::Stopped;
                snapshot_.intent = PlaybackIntent::Pause;
                snapshot_.session.reset();
                snapshot_.positionMs = 0;
                snapshot_.bufferedMs = 0;
            } else if constexpr (std::is_same_v<Event, PlaybackEnded>) {
                if (!isCurrent(snapshot_, value.context)) {
                    return invalidState("player.stale_ended");
                }
                snapshot_.state = PlaybackState::Ended;
            } else if constexpr (std::is_same_v<Event, PlaybackFailed>) {
                if (!isCurrent(snapshot_, value.context)) {
                    return invalidState("player.stale_failure");
                }
                snapshot_.state = PlaybackState::Failed;
                snapshot_.error = value.error;
                snapshot_.session.reset();
            }
            commitChange();
            return snapshot_;
        },
        event);
}

void PlayerService::refreshCapabilities() noexcept {
    const bool hasItem      = item_.has_value();
    snapshot_.canPlay       = hasItem && snapshot_.state != PlaybackState::Playing;
    snapshot_.canSeek       = hasItem && snapshot_.durationMs.has_value();
    snapshot_.canGoNext     = false;
    snapshot_.canGoPrevious = false;
}

void PlayerService::commitChange() noexcept {
    refreshCapabilities();
    ++snapshot_.revision;
}

}  // namespace toneferry::core::application
