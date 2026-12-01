#include "toneferry/core/application/player_contract.hpp"

#include <algorithm>
#include <chrono>
#include <type_traits>
#include <utility>

namespace toneferry::core::application {
namespace {

PlayerResult invalidState(const PlaybackSnapshot& snapshot, const char* messageKey) {
    return std::unexpected(PlayerError{
        .error =
            domain::ServiceError{.code = domain::ErrorCode::InvalidState, .messageKey = messageKey, .safeDetails = {}},
        .snapshot = snapshot,
    });
}

PlayerResult invalidArgument(const PlaybackSnapshot& snapshot, const char* messageKey) {
    return std::unexpected(PlayerError{
        .error    = domain::ServiceError{.code        = domain::ErrorCode::InvalidArgument,
                                         .messageKey  = messageKey,
                                         .safeDetails = {}},
        .snapshot = snapshot,
    });
}

bool isCurrent(const PlaybackSnapshot& snapshot, const PlaybackEventContext& context,
               domain::SteadyTimePoint now) noexcept {
    return snapshot.state != PlaybackState::Ended && snapshot.state != PlaybackState::Failed && snapshot.operation &&
           context.operation && *snapshot.operation == *context.operation && snapshot.session &&
           *snapshot.session == context.session && snapshot.generation == context.generation &&
           !context.cancellation.isCancelled() && now < context.deadline;
}

bool isActiveState(PlaybackState state) noexcept {
    return state == PlaybackState::Resolving || state == PlaybackState::Buffering || state == PlaybackState::Playing ||
           state == PlaybackState::Paused || state == PlaybackState::Seeking || state == PlaybackState::Switching;
}

}  // namespace

PlayerResult PlayerService::handle(const PlayerCommand& command) {
    return std::visit(
        [this](const auto& value) -> PlayerResult {
            using Command = std::decay_t<decltype(value)>;

            if constexpr (std::is_same_v<Command, LoadCommand>) {
                if (value.item.durationMs && *value.item.durationMs == 0) {
                    return invalidArgument(snapshot_, "player.invalid_duration");
                }
                operationCancellation_.cancel();
                item_                         = value.item;
                const auto previousGeneration = snapshot_.generation;
                const bool invalidatesSession = snapshot_.session.has_value() || snapshot_.state != PlaybackState::Idle;
                snapshot_.session.reset();
                snapshot_.operation.reset();
                snapshot_.generation  = previousGeneration + (invalidatesSession ? 1U : 0U);
                snapshot_.currentItem = value.item.queueItem;
                snapshot_.track       = value.item.track;
                snapshot_.durationMs  = value.item.durationMs;
                snapshot_.positionMs  = 0;
                snapshot_.bufferedMs  = 0;
                snapshot_.error.reset();
                snapshot_.intent        = value.playImmediately ? PlaybackIntent::Play : PlaybackIntent::Pause;
                snapshot_.state         = value.playImmediately ? PlaybackState::Resolving : PlaybackState::Stopped;
                snapshot_.userInitiated = value.playImmediately;
                if (value.playImmediately) {
                    snapshot_.operation = domain::OperationId{domain::Uuid::randomV4()};
                    snapshot_.session   = domain::PlaybackSessionId{domain::Uuid::randomV4()};
                    if (snapshot_.generation == 0) {
                        snapshot_.generation = 1;
                    }
                }
                snapshot_.pipelineRetained = false;
                operationCancellation_     = domain::CancellationToken{};
                operationDeadline_         = domain::SteadyTimePoint::max();
                commitChange();
                return snapshot_;
            } else if constexpr (std::is_same_v<Command, PlayCommand>) {
                if (!item_) {
                    return invalidState(snapshot_, "player.no_current_item");
                }
                if (snapshot_.state == PlaybackState::Ended) {
                    return invalidState(snapshot_, "player.play_invalid_state");
                }
                const auto previousIntent = snapshot_.intent;
                snapshot_.intent          = PlaybackIntent::Play;
                snapshot_.userInitiated   = true;
                if (snapshot_.state == PlaybackState::Paused && snapshot_.session && snapshot_.pipelineRetained) {
                    snapshot_.state = PlaybackState::Playing;
                } else if (snapshot_.state == PlaybackState::Paused || snapshot_.state == PlaybackState::Stopped) {
                    operationCancellation_.cancel();
                    operationCancellation_ = domain::CancellationToken{};
                    operationDeadline_     = domain::SteadyTimePoint::max();
                    snapshot_.state        = PlaybackState::Resolving;
                    snapshot_.session      = domain::PlaybackSessionId{domain::Uuid::randomV4()};
                    snapshot_.operation    = domain::OperationId{domain::Uuid::randomV4()};
                    ++snapshot_.generation;
                    snapshot_.error.reset();
                    snapshot_.pipelineRetained = false;
                } else if (snapshot_.state == PlaybackState::Failed) {
                    snapshot_.state   = PlaybackState::Resolving;
                    snapshot_.session = snapshot_.session.value_or(domain::PlaybackSessionId{domain::Uuid::randomV4()});
                    snapshot_.operation = domain::OperationId{domain::Uuid::randomV4()};
                    ++snapshot_.generation;
                    snapshot_.error.reset();
                    snapshot_.pipelineRetained = false;
                    operationCancellation_.cancel();
                    operationCancellation_ = domain::CancellationToken{};
                    operationDeadline_     = domain::SteadyTimePoint::max();
                } else if (snapshot_.state == PlaybackState::Playing) {
                    return snapshot_;
                } else if (snapshot_.state == PlaybackState::Resolving || snapshot_.state == PlaybackState::Buffering ||
                           snapshot_.state == PlaybackState::Seeking || snapshot_.state == PlaybackState::Switching) {
                    if (previousIntent != PlaybackIntent::Play) {
                        commitChange();
                    }
                    return snapshot_;
                } else {
                    return invalidState(snapshot_, "player.play_invalid_state");
                }
                commitChange();
                return snapshot_;
            } else if constexpr (std::is_same_v<Command, PauseCommand>) {
                if (!item_) {
                    return invalidState(snapshot_, "player.no_current_item");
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
                    if (snapshot_.intent == PlaybackIntent::Pause) {
                        return snapshot_;
                    }
                    snapshot_.intent        = PlaybackIntent::Pause;
                    snapshot_.userInitiated = true;
                    commitChange();
                    return snapshot_;
                }
                return invalidState(snapshot_, "player.pause_invalid_state");
            } else if constexpr (std::is_same_v<Command, ResumeCommand>) {
                if (!item_) {
                    return invalidState(snapshot_, "player.no_current_item");
                }
                if (snapshot_.state == PlaybackState::Resolving || snapshot_.state == PlaybackState::Buffering ||
                    snapshot_.state == PlaybackState::Seeking || snapshot_.state == PlaybackState::Switching) {
                    if (snapshot_.intent != PlaybackIntent::Play) {
                        snapshot_.intent        = PlaybackIntent::Play;
                        snapshot_.userInitiated = true;
                        commitChange();
                    }
                    return snapshot_;
                }
                if (snapshot_.state == PlaybackState::Playing) {
                    return snapshot_;
                }
                if (snapshot_.state != PlaybackState::Paused) {
                    return invalidState(snapshot_, "player.resume_invalid_state");
                }
                snapshot_.intent        = PlaybackIntent::Play;
                snapshot_.userInitiated = true;
                if (snapshot_.session && snapshot_.pipelineRetained) {
                    snapshot_.state = PlaybackState::Playing;
                } else {
                    operationCancellation_.cancel();
                    operationCancellation_ = domain::CancellationToken{};
                    operationDeadline_     = domain::SteadyTimePoint::max();
                    snapshot_.session.reset();
                    snapshot_.state     = PlaybackState::Resolving;
                    snapshot_.session   = domain::PlaybackSessionId{domain::Uuid::randomV4()};
                    snapshot_.operation = domain::OperationId{domain::Uuid::randomV4()};
                    ++snapshot_.generation;
                    snapshot_.error.reset();
                    snapshot_.pipelineRetained = false;
                }
                commitChange();
                return snapshot_;
            } else if constexpr (std::is_same_v<Command, StopCommand>) {
                if (!item_) {
                    return invalidState(snapshot_, "player.no_current_item");
                }
                snapshot_.state  = PlaybackState::Stopped;
                snapshot_.intent = PlaybackIntent::Pause;
                snapshot_.session.reset();
                snapshot_.operation.reset();
                operationCancellation_.cancel();
                operationDeadline_ = domain::SteadyTimePoint::max();
                ++snapshot_.generation;
                snapshot_.pipelineRetained = false;
                snapshot_.positionMs       = 0;
                snapshot_.bufferedMs       = 0;
                snapshot_.userInitiated    = true;
                commitChange();
                return snapshot_;
            } else if constexpr (std::is_same_v<Command, SeekCommand>) {
                if (!item_ || !snapshot_.durationMs) {
                    return invalidState(snapshot_, "player.seek_unavailable");
                }
                const bool seekAllowed =
                    snapshot_.state == PlaybackState::Buffering || snapshot_.state == PlaybackState::Playing ||
                    snapshot_.state == PlaybackState::Paused || snapshot_.state == PlaybackState::Seeking;
                if (!seekAllowed) {
                    return invalidState(snapshot_, "player.seek_unavailable");
                }
                snapshot_.positionMs      = std::min(value.positionMs, *snapshot_.durationMs);
                const bool releasedPaused = snapshot_.state == PlaybackState::Paused && !snapshot_.session;
                if (!releasedPaused) {
                    ++snapshot_.generation;
                    snapshot_.state            = PlaybackState::Seeking;
                    snapshot_.pipelineRetained = false;
                    snapshot_.operation        = domain::OperationId{domain::Uuid::randomV4()};
                    operationCancellation_.cancel();
                    operationCancellation_ = domain::CancellationToken{};
                    operationDeadline_     = domain::SteadyTimePoint::max();
                }
                snapshot_.userInitiated = true;
                commitChange();
                return snapshot_;
            }
        },
        command);
}

PlayerResult PlayerService::handle(const PlayerEvent& event) {
    return std::visit(
        [this](const auto& value) -> PlayerResult {
            using Event = std::decay_t<decltype(value)>;

            if constexpr (std::is_same_v<Event, ResolutionStarted>) {
                if (!isCurrent(snapshot_, value.context, std::chrono::steady_clock::now())) {
                    return snapshot_;
                }
                if (snapshot_.state == PlaybackState::Resolving) {
                    return snapshot_;
                }
                return invalidState(snapshot_, "player.resolution_started_invalid_state");
            } else if constexpr (std::is_same_v<Event, BufferingStarted>) {
                if (!isCurrent(snapshot_, value.context, std::chrono::steady_clock::now())) {
                    return snapshot_;
                }
                if (snapshot_.state == PlaybackState::Buffering) {
                    return snapshot_;
                }
                if (snapshot_.state != PlaybackState::Resolving && snapshot_.state != PlaybackState::Seeking &&
                    snapshot_.state != PlaybackState::Switching) {
                    return invalidState(snapshot_, "player.buffering_started_invalid_state");
                }
                snapshot_.state = PlaybackState::Buffering;
            } else if constexpr (std::is_same_v<Event, PlaybackStarted>) {
                if (!isCurrent(snapshot_, value.context, std::chrono::steady_clock::now())) {
                    return snapshot_;
                }
                if (snapshot_.state != PlaybackState::Buffering) {
                    return invalidState(snapshot_, "player.playback_started_invalid_state");
                }
                snapshot_.state =
                    snapshot_.intent == PlaybackIntent::Play ? PlaybackState::Playing : PlaybackState::Paused;
                snapshot_.pipelineRetained = true;
            } else if constexpr (std::is_same_v<Event, PlaybackPaused>) {
                if (!isCurrent(snapshot_, value.context, std::chrono::steady_clock::now())) {
                    return snapshot_;
                }
                if (snapshot_.state != PlaybackState::Playing && snapshot_.state != PlaybackState::Buffering &&
                    snapshot_.state != PlaybackState::Seeking && snapshot_.state != PlaybackState::Switching) {
                    return invalidState(snapshot_, "player.playback_paused_invalid_state");
                }
                snapshot_.state            = PlaybackState::Paused;
                snapshot_.intent           = PlaybackIntent::Pause;
                snapshot_.pipelineRetained = value.pipelineRetained;
                if (!value.pipelineRetained) {
                    snapshot_.session.reset();
                    snapshot_.operation.reset();
                    operationCancellation_.cancel();
                    operationDeadline_ = domain::SteadyTimePoint::max();
                }
            } else if constexpr (std::is_same_v<Event, PlaybackStopped>) {
                if (!isCurrent(snapshot_, value.context, std::chrono::steady_clock::now())) {
                    return snapshot_;
                }
                if (!isActiveState(snapshot_.state)) {
                    return invalidState(snapshot_, "player.playback_stopped_invalid_state");
                }
                snapshot_.state  = PlaybackState::Stopped;
                snapshot_.intent = PlaybackIntent::Pause;
                snapshot_.session.reset();
                snapshot_.operation.reset();
                operationCancellation_.cancel();
                operationDeadline_ = domain::SteadyTimePoint::max();
                ++snapshot_.generation;
                snapshot_.pipelineRetained = false;
                snapshot_.positionMs       = 0;
                snapshot_.bufferedMs       = 0;
            } else if constexpr (std::is_same_v<Event, PlaybackEnded>) {
                if (!isCurrent(snapshot_, value.context, std::chrono::steady_clock::now())) {
                    return snapshot_;
                }
                if (snapshot_.state != PlaybackState::Playing) {
                    return invalidState(snapshot_, "player.playback_ended_invalid_state");
                }
                snapshot_.state  = PlaybackState::Stopped;
                snapshot_.intent = PlaybackIntent::Pause;
                snapshot_.session.reset();
                snapshot_.operation.reset();
                operationCancellation_.cancel();
                operationDeadline_ = domain::SteadyTimePoint::max();
                ++snapshot_.generation;
                snapshot_.pipelineRetained = false;
                snapshot_.positionMs       = 0;
                snapshot_.bufferedMs       = 0;
            } else if constexpr (std::is_same_v<Event, PlaybackFailed>) {
                if (!isCurrent(snapshot_, value.context, std::chrono::steady_clock::now())) {
                    return snapshot_;
                }
                if (snapshot_.state != PlaybackState::Resolving && snapshot_.state != PlaybackState::Buffering &&
                    snapshot_.state != PlaybackState::Playing && snapshot_.state != PlaybackState::Seeking &&
                    snapshot_.state != PlaybackState::Switching) {
                    return invalidState(snapshot_, "player.playback_failed_invalid_state");
                }
                snapshot_.state            = PlaybackState::Failed;
                snapshot_.error            = value.error;
                snapshot_.pipelineRetained = false;
                operationCancellation_.cancel();
                operationDeadline_ = domain::SteadyTimePoint::max();
            }
            commitChange();
            return snapshot_;
        },
        event);
}

void PlayerService::refreshCapabilities() noexcept {
    const bool hasItem     = item_.has_value();
    snapshot_.canPlay      = hasItem && snapshot_.state != PlaybackState::Ended;
    const bool seekAllowed = snapshot_.state == PlaybackState::Buffering || snapshot_.state == PlaybackState::Playing ||
                             snapshot_.state == PlaybackState::Paused || snapshot_.state == PlaybackState::Seeking;
    snapshot_.canSeek      = hasItem && snapshot_.durationMs.has_value() && seekAllowed;
    snapshot_.canGoNext    = false;
    snapshot_.canGoPrevious = false;
}

PlaybackEventContext PlayerService::eventContext() const noexcept {
    return PlaybackEventContext{
        .operation    = snapshot_.operation,
        .session      = snapshot_.session.value_or(domain::PlaybackSessionId{domain::Uuid::randomV4()}),
        .generation   = snapshot_.generation,
        .cancellation = operationCancellation_.observe(),
        .deadline     = operationDeadline_,
    };
}

void PlayerService::commitChange() noexcept {
    refreshCapabilities();
    ++snapshot_.revision;
}

}  // namespace toneferry::core::application
