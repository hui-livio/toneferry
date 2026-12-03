#include "toneferry/core/application/player_contract.hpp"

#include <algorithm>
#include <concepts>
#include <stdexcept>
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

PlayerService::PlayerService(Clock clock) : clock_(std::move(clock)) {
    if (!clock_) {
        throw std::invalid_argument("PlayerService requires a monotonic clock");
    }
}

PlayerResult PlayerService::handle(const PlayerCommand& command) {
    return std::visit(
        [this]<typename Command>(const Command& value) -> PlayerResult {
            if constexpr (std::same_as<Command, LoadCommand>) {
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
            } else if constexpr (std::same_as<Command, PlayCommand>) {
                if (!item_) {
                    return invalidState(snapshot_, "player.no_current_item");
                }
                if (snapshot_.state == PlaybackState::Ended) {
                    return invalidState(snapshot_, "player.play_invalid_state");
                }
                if (snapshot_.state == PlaybackState::Paused && snapshot_.session && snapshot_.pipelineRetained) {
                    return resumeRetainedPipeline();
                }
                const auto previousIntent = snapshot_.intent;
                snapshot_.intent          = PlaybackIntent::Play;
                snapshot_.userInitiated   = true;
                if (snapshot_.state == PlaybackState::Paused || snapshot_.state == PlaybackState::Stopped) {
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
            } else if constexpr (std::same_as<Command, PauseCommand>) {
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
            } else if constexpr (std::same_as<Command, ResumeCommand>) {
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
                if (snapshot_.session && snapshot_.pipelineRetained) {
                    return resumeRetainedPipeline();
                }
                snapshot_.intent        = PlaybackIntent::Play;
                snapshot_.userInitiated = true;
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
                commitChange();
                return snapshot_;
            } else if constexpr (std::same_as<Command, StopCommand>) {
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
            } else if constexpr (std::same_as<Command, SeekCommand>) {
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
        [this]<typename Event>(const Event& value) -> PlayerResult {
            const auto now = clock_();
            if (!isCurrent(snapshot_, value.context, now)) {
                return snapshot_;
            }

            if constexpr (std::same_as<Event, ResolutionStarted>) {
                if (snapshot_.state == PlaybackState::Resolving) {
                    return snapshot_;
                }
                return invalidState(snapshot_, "player.resolution_started_invalid_state");
            } else if constexpr (std::same_as<Event, BufferingStarted>) {
                if (snapshot_.state == PlaybackState::Buffering) {
                    return snapshot_;
                }
                if (snapshot_.state != PlaybackState::Resolving && snapshot_.state != PlaybackState::Seeking &&
                    snapshot_.state != PlaybackState::Switching) {
                    return invalidState(snapshot_, "player.buffering_started_invalid_state");
                }
                snapshot_.state = PlaybackState::Buffering;
            } else if constexpr (std::same_as<Event, PlaybackStarted>) {
                if (snapshot_.state != PlaybackState::Buffering) {
                    return invalidState(snapshot_, "player.playback_started_invalid_state");
                }
                if (value.startedAt > now) {
                    return invalidArgument(snapshot_, "player.playback_started_in_future");
                }
                if (snapshot_.intent == PlaybackIntent::Play) {
                    beginPlaying(value.startedAt);
                } else {
                    snapshot_.state = PlaybackState::Paused;
                }
                snapshot_.pipelineRetained = true;
            } else if constexpr (std::same_as<Event, PlaybackClockUpdated>) {
                const auto& sample = value.clock;
                if (snapshot_.state != PlaybackState::Playing || sample.session != value.context.session ||
                    sample.generation != value.context.generation || sample.sampledAt <= clockSampleFloor_ ||
                    sample.sampledAt > now) {
                    return snapshot_;
                }
                clockSampleFloor_ = sample.sampledAt;
                const auto position =
                    snapshot_.durationMs ? std::min(sample.positionMs, *snapshot_.durationMs) : sample.positionMs;
                if (position <= snapshot_.positionMs) {
                    return snapshot_;
                }
                snapshot_.positionMs = position;
            } else if constexpr (std::same_as<Event, PlaybackPaused>) {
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
            } else if constexpr (std::same_as<Event, PlaybackStopped>) {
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
            } else if constexpr (std::same_as<Event, PlaybackEnded>) {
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
            } else if constexpr (std::same_as<Event, PlaybackFailed>) {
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

PlayerResult PlayerService::resumeRetainedPipeline() {
    // A custom clock may throw: read it before changing any observable player state.
    const auto resumedAt = clock_();
    beginPlaying(resumedAt);
    snapshot_.intent        = PlaybackIntent::Play;
    snapshot_.userInitiated = true;
    commitChange();
    return snapshot_;
}

void PlayerService::beginPlaying(domain::SteadyTimePoint at) noexcept {
    // Resuming a retained pipeline keeps its generation. Fence off samples from before this Playing interval.
    snapshot_.state   = PlaybackState::Playing;
    clockSampleFloor_ = at;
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
