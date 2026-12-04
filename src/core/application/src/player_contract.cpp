#include "toneferry/core/application/player_contract.hpp"

#include <algorithm>
#include <concepts>
#include <limits>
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

bool matchesAttempt(const PlaybackSnapshot& snapshot, const PlaybackEventContext& context) noexcept {
    return snapshot.state != PlaybackState::Ended && snapshot.state != PlaybackState::Failed && snapshot.operation &&
           context.operation && *snapshot.operation == *context.operation && snapshot.session &&
           *snapshot.session == context.session && snapshot.generation == context.generation;
}

bool activeContext(const PlaybackEventContext& context, domain::SteadyTimePoint now) noexcept {
    return !context.cancellation.isCancelled() && now < context.deadline;
}

bool sameStart(const PlaybackStarted& a, const PlaybackStarted& b) noexcept {
    return a.reference() == b.reference() && a.startPositionMs == b.startPositionMs && a.source == b.source;
}

std::uint32_t clampToDuration(std::uint32_t positionMs, std::optional<std::uint32_t> durationMs) noexcept {
    return durationMs ? std::min(positionMs, *durationMs) : positionMs;
}

bool isPreparing(PlaybackState state) noexcept {
    return state == PlaybackState::Resolving || state == PlaybackState::Buffering || state == PlaybackState::Seeking ||
           state == PlaybackState::Switching;
}

bool isActiveState(PlaybackState state) noexcept {
    return isPreparing(state) || state == PlaybackState::Playing || state == PlaybackState::Paused;
}

bool authorized(const PendingSourceSwitch& pending, const SourceSwitchPermit& permit,
                domain::SteadyTimePoint at) noexcept {
    return pending.verified && pending.verified->permit == permit && at >= pending.verified->issuedAt;
}

bool validOutputClock(const audio::AudioClockSnapshot& clock, const PlaybackSnapshot& snapshot,
                      domain::SteadyTimePoint now) noexcept {
    return clock.session == snapshot.session && clock.generation == snapshot.generation && clock.sampleRate != 0 &&
           clock.sampledAt <= now && clock.confirmedPositionMs <= clock.sampledPositionMs &&
           clock.sampledPositionMs <= clock.positionMs &&
           (!clock.exactFrameCount || clock.sampledPositionMs == clock.confirmedPositionMs) &&
           (!clock.precise || (clock.exactFrameCount && clock.positionMs == clock.confirmedPositionMs));
}

bool coversCheckpoint(const audio::AudioClockSnapshot& clock, domain::SteadyTimePoint sampledAt,
                      std::uint32_t confirmedMs) noexcept {
    return clock.sampledAt >= sampledAt && clock.confirmedPositionMs >= confirmedMs;
}

} /* namespace */

PlayerService::PlayerService(Clock clock) : clock_(std::move(clock)) {
    if (!clock_) {
        throw std::invalid_argument("PlayerService requires a monotonic clock");
    }
}

PlayerResult PlayerService::handle(const PlayerCommand& command) {
    return std::visit(
        [this]<typename Command>(const Command& value) -> PlayerResult {
            if constexpr (std::same_as<Command, PlayCommand> || std::same_as<Command, ResumeCommand>) {
                if (!item_) {
                    return invalidState(snapshot_, "player.no_current_item");
                }
                if (isPreparing(snapshot_.state) || (snapshot_.state == PlaybackState::Paused && snapshot_.session)) {
                    if (snapshot_.intent == PlaybackIntent::Play) {
                        return snapshot_;
                    }
                    return resumeCurrentAttempt();
                }
                if (snapshot_.state == PlaybackState::Playing) {
                    return snapshot_;
                }
                if (snapshot_.state != PlaybackState::Paused &&
                    !(std::same_as<Command, PlayCommand> &&
                      (snapshot_.state == PlaybackState::Failed || snapshot_.state == PlaybackState::Stopped))) {
                    return invalidState(snapshot_, std::same_as<Command, PlayCommand> ? "player.play_invalid_state"
                                                                                      : "player.resume_invalid_state");
                }
                if (snapshot_.state == PlaybackState::Paused && snapshot_.atConfirmedEnd &&
                    !snapshot_.pendingSourceSwitch) {
                    /* Single-item natural completion was deferred by Pause; resume is not a replay. */
                    stopPlayback();
                } else {
                    beginAttempt();
                    snapshot_.intent = PlaybackIntent::Play;
                }
                snapshot_.userInitiated = true;
                commitChange();
                return snapshot_;
            } else if constexpr (std::same_as<Command, LoadCommand>) {
                if (value.item.durationMs && *value.item.durationMs == 0) {
                    return invalidArgument(snapshot_, "player.invalid_duration");
                }
                operationCancellation_.cancel();
                item_            = value.item;
                snapshot_.source = item_->source ? std::optional{item_->source->id} : std::nullopt;
                discardPendingNavigation();
                snapshot_.atConfirmedEnd = false;
                snapshot_.pendingPauseRequest.reset();
                resetOutputObservations();
                lastAudibleOrSavedMs_         = 0;
                const auto previousGeneration = snapshot_.generation;
                const bool invalidatesSession = snapshot_.session.has_value() || snapshot_.state != PlaybackState::Idle;
                snapshot_.session.reset();
                snapshot_.operation.reset();
                snapshot_.generation       = previousGeneration + (invalidatesSession ? 1U : 0U);
                snapshot_.currentItem      = value.item.queueItem;
                snapshot_.track            = value.item.track;
                snapshot_.durationMs       = value.item.durationMs;
                snapshot_.durationMeasured = false;
                snapshot_.positionMs       = 0;
                snapshot_.bufferedMs       = 0;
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
            } else if constexpr (std::same_as<Command, PauseCommand>) {
                if (!item_) {
                    return invalidState(snapshot_, "player.no_current_item");
                }
                if (!isActiveState(snapshot_.state)) {
                    return invalidState(snapshot_, "player.pause_invalid_state");
                }
                if (snapshot_.intent == PlaybackIntent::Pause) {
                    return snapshot_;
                }
                if (hasClockAnchor()) {
                    snapshot_.state = PlaybackState::Paused;
                }
                snapshot_.intent = PlaybackIntent::Pause;
                requestOutputPause();
                snapshot_.userInitiated = true;
                commitChange();
                return snapshot_;
            } else if constexpr (std::same_as<Command, StopCommand>) {
                if (!item_) {
                    return invalidState(snapshot_, "player.no_current_item");
                }
                stopPlayback();
                snapshot_.userInitiated = true;
                commitChange();
                return snapshot_;
            } else if constexpr (std::same_as<Command, SeekCommand>) {
                if (value.expectedItem && value.expectedItem != snapshot_.currentItem) {
                    return snapshot_;
                }
                return seekTo(clampToDuration(value.positionMs, snapshot_.durationMs));
            } else if constexpr (std::same_as<Command, SeekByCommand>) {
                if (!snapshot_.canSeek) {
                    return invalidState(snapshot_, "player.seek_unavailable");
                }
                const bool atEnd = snapshot_.atConfirmedEnd && !pendingOutputStart_;
                if (value.offsetMs > 0 && atEnd) {
                    return snapshot_; /* EOF has no successor even when the terminal position was not measured. */
                }
                /* Bound the delta before adding, including INT64_MIN and INT64_MAX. */
                const std::int64_t base  = pendingSeekTargetMs_.value_or(lastAudibleOrSavedMs_);
                const std::int64_t end   = snapshot_.durationMs.value_or(std::numeric_limits<std::uint32_t>::max());
                const auto         delta = std::clamp(value.offsetMs, -base, end - base);
                /* At unmeasured EOF the last display may still be zero. Back means seek to the beginning. */
                if (delta == 0 && !(value.offsetMs < 0 && atEnd)) {
                    return snapshot_;
                }
                return seekTo(static_cast<std::uint32_t>(base + delta));
            } else if constexpr (std::same_as<Command, SwitchSourceCommand>) {
                return switchSource(value);
            }
        },
        command);
}

/* A release discards the physical attempt, not the user's uncompleted navigation. */
void PlayerService::beginAttempt() {
    domain::CancellationToken nextCancellation;
    operationCancellation_.cancel();
    snapshot_.pendingPauseRequest.reset();
    resetOutputObservations();
    if (snapshot_.pendingSourceSwitch) {
        snapshot_.pendingSourceSwitch->verified.reset();
    }
    operationCancellation_ = std::move(nextCancellation);
    operationDeadline_     = domain::SteadyTimePoint::max();
    snapshot_.operation    = domain::OperationId{domain::Uuid::randomV4()};
    if (!snapshot_.session) {
        snapshot_.session = domain::PlaybackSessionId{domain::Uuid::randomV4()};
    }
    ++snapshot_.generation;
    snapshot_.state            = snapshot_.pendingSourceSwitch ? PlaybackState::Switching
                                 : pendingSeekTargetMs_        ? PlaybackState::Seeking
                                                               : PlaybackState::Resolving;
    snapshot_.positionMs       = pendingSeekTargetMs_.value_or(lastAudibleOrSavedMs_);
    snapshot_.pipelineRetained = false;
    snapshot_.bufferedMs       = 0;
    snapshot_.error.reset();
}

void PlayerService::requestOutputPause() noexcept {
    /* The output can accept a pause even if its buffering notification is still queued. */
    if (pendingOutputStart_) {
        snapshot_.pipelineRetained = true;
    }
    if (snapshot_.pipelineRetained && !snapshot_.pendingPauseRequest) {
        snapshot_.pendingPauseRequest = PauseRequestId{snapshot_.revision + 1};
    }
}

PlayerResult PlayerService::seekTo(std::uint32_t targetMs) {
    if (!snapshot_.canSeek) {
        return invalidState(snapshot_, "player.seek_unavailable");
    }
    if (snapshot_.state == PlaybackState::Paused && !snapshot_.session) {
        const bool sameEnd = snapshot_.durationMeasured && snapshot_.durationMs == targetMs;
        if (!pendingSeekTargetMs_ && targetMs == lastAudibleOrSavedMs_ && (!snapshot_.atConfirmedEnd || sameEnd)) {
            return snapshot_;
        }
        /* A new seek made without a pipeline explicitly replaces any suspended navigation. */
        discardPendingNavigation();
        lastAudibleOrSavedMs_ = targetMs; /* No pipeline to seek; save the requested resume position. */
    } else {
        installPendingStart(); /* A superseding seek keeps the already landed binding and recovery position. */
        discardPendingNavigation();
        pendingSeekTargetMs_ = targetMs;
        beginAttempt();
    }
    snapshot_.atConfirmedEnd = false;
    snapshot_.positionMs     = targetMs;
    snapshot_.userInitiated  = true;
    commitChange();
    return snapshot_;
}

PlayerResult PlayerService::switchSource(const SwitchSourceCommand& command) {
    if (!item_) {
        return invalidState(snapshot_, "player.source_switch_unavailable");
    }
    if (command.expectedItem != snapshot_.currentItem) {
        return snapshot_; /* Selection dialog belonged to another item. */
    }
    if (command.mode != SwitchStartMode::FromStart && command.mode != SwitchStartMode::FromCurrentPosition) {
        return invalidArgument(snapshot_, "player.invalid_switch_start_mode");
    }
    const auto& pending = snapshot_.pendingSourceSwitch;
    if (!pending && snapshot_.state != PlaybackState::Playing && snapshot_.state != PlaybackState::Paused &&
        snapshot_.state != PlaybackState::Failed) {
        return invalidState(snapshot_, "player.source_switch_unavailable");
    }
    if (pending && pending->target == command.target && pending->mode == command.mode) {
        return snapshot_;
    }
    const bool retry = snapshot_.state == PlaybackState::Failed;
    installPendingStart();
    discardPendingNavigation();
    snapshot_.pendingSourceSwitch = PendingSourceSwitch{
        command.target, command.mode, command.mode == SwitchStartMode::FromStart ? 0U : lastAudibleOrSavedMs_};
    beginAttempt();
    if (retry) {
        snapshot_.intent = PlaybackIntent::Play;
    }
    snapshot_.userInitiated = true;
    commitChange();
    return snapshot_;
}

PlayerResult PlayerService::handle(const PlayerEvent& event) {
    return std::visit(
        [this]<typename Event>(const Event& value) -> PlayerResult {
            const auto now = clock_();
            if (!matchesAttempt(snapshot_, value.context)) {
                return snapshot_;
            }
            /* Reject expired work, not the result of a physical operation that already happened. A start
             * is also evidence for teardown; acceptStart gates its publication separately. */
            if constexpr (!(std::same_as<Event, PlaybackPaused> || std::same_as<Event, PlaybackStopped> ||
                            std::same_as<Event, PlaybackEnded> || std::same_as<Event, PlaybackFailed> ||
                            std::same_as<Event, PlaybackStarted>)) {
                if (!activeContext(value.context, now)) {
                    return snapshot_;
                }
            }

            const bool pausedBeforeAnchor =
                snapshot_.state == PlaybackState::Paused && snapshot_.pipelineRetained && !hasClockAnchor();
            if constexpr (std::same_as<Event, ResolutionStarted>) {
                if (snapshot_.state == PlaybackState::Resolving) {
                    return snapshot_;
                }
                return invalidState(snapshot_, "player.resolution_started_invalid_state");
            } else if constexpr (std::same_as<Event, SourceSwitchPrepared>) {
                auto& pending = snapshot_.pendingSourceSwitch;
                if (!pending) {
                    return snapshot_;
                }
                if (value.track != snapshot_.track || value.source.id != pending->target ||
                    value.startPositionMs != pending->targetPositionMs ||
                    (pending->verified && value.source != pending->verified->source) ||
                    (pending->mode == SwitchStartMode::FromCurrentPosition &&
                     (!value.source.seekable || !value.timelineAligned))) {
                    return failSource(domain::ErrorCode::ResolveFailed, "player.source_switch_unverified",
                                      pending->target);
                }
                if (pending->verified) {
                    return snapshot_; /* Do not overwrite accepted evidence on redelivery. */
                }
                pending->verified =
                    VerifiedSourceSwitch{value.source, SourceSwitchPermit{domain::Uuid::randomV4()}, now};
                bufferingObserved_ = true; /* Preparation authorizes this candidate's buffering phase. */
                if (snapshot_.state == PlaybackState::Switching) {
                    snapshot_.state = PlaybackState::Buffering;
                }
            } else if constexpr (std::same_as<Event, BufferingStarted>) {
                if (snapshot_.pendingSourceSwitch && !snapshot_.pendingSourceSwitch->verified) {
                    return snapshot_; /* Buffer availability alone does not verify a candidate. */
                }
                if (bufferingObserved_) {
                    return snapshot_;
                }
                if (!isPreparing(snapshot_.state) && !pausedBeforeAnchor) {
                    return invalidState(snapshot_, "player.buffering_started_invalid_state");
                }
                bufferingObserved_ = true;
                if (canPublishPendingStart()) {
                    return publishStart();
                }
                if (snapshot_.state == PlaybackState::Buffering || pausedBeforeAnchor) {
                    return snapshot_;
                }
                snapshot_.state = PlaybackState::Buffering;
            } else if constexpr (std::same_as<Event, OutputControlReady>) {
                if (snapshot_.pipelineRetained) {
                    return snapshot_;
                }
                snapshot_.pipelineRetained = true;
                if (snapshot_.intent == PlaybackIntent::Pause) {
                    requestOutputPause(); /* Readiness, not a phase name, makes a physical ACK possible. */
                }
            } else if constexpr (std::same_as<Event, PlaybackStarted>) {
                return acceptStart(value, now);
            } else if constexpr (std::same_as<Event, PlaybackClockUpdated>) {
                const auto& sample = value.clock;
                if (!knownStart() || !validOutputClock(sample, snapshot_, now) ||
                    sample.sampledAt <= lastClockSampleAt_) {
                    return snapshot_;
                }
                /* Update the output's navigation checkpoint even if its public phase is delayed. */
                lastClockSampleAt_        = sample.sampledAt;
                confirmedPositionFloorMs_ = std::max(confirmedPositionFloorMs_, sample.confirmedPositionMs);
                const auto oldDuration    = snapshot_.durationMs;
                const bool audible = snapshot_.intent == PlaybackIntent::Play && !snapshot_.pendingPauseRequest &&
                                     sample.sampledAt > displayAfter_ && (hasClockAnchor() || canPublishPendingStart());
                const auto position   = observedPosition(audible ? sample.positionMs : confirmedPositionFloorMs_);
                lastAudibleOrSavedMs_ = std::max(lastAudibleOrSavedMs_, position);
                if (audible && snapshot_.state == PlaybackState::Playing &&
                    lastAudibleOrSavedMs_ > snapshot_.positionMs) {
                    snapshot_.positionMs = lastAudibleOrSavedMs_;
                } else if (oldDuration == snapshot_.durationMs) {
                    return snapshot_;
                }
            } else if constexpr (std::same_as<Event, PlaybackPaused>) {
                return acceptPause(value, now);
            } else if constexpr (std::same_as<Event, PlaybackStopped>) {
                if (!isActiveState(snapshot_.state)) {
                    return invalidState(snapshot_, "player.playback_stopped_invalid_state");
                }
                stopPlayback();
            } else if constexpr (std::same_as<Event, PlaybackEnded>) {
                return acceptEnd(value.drain, now);
            } else if constexpr (std::same_as<Event, PlaybackFailed>) {
                if (!isActiveState(snapshot_.state)) {
                    return invalidState(snapshot_, "player.playback_failed_invalid_state");
                }
                return acceptFailure(value.failure, now);
            }
            commitChange();
            return snapshot_;
        },
        event);
}

bool PlayerService::canPublishPendingStart() const noexcept {
    if (!pendingOutputStart_) {
        return false;
    }
    const auto& [start, receivedInBudget] = *pendingOutputStart_;
    /* A late first delivery needs a newer same-generation resume to grant Play. */
    return snapshot_.intent == PlaybackIntent::Pause || receivedInBudget ||
           (lastResumeAt_ && start.startedAt <= *lastResumeAt_ &&
            start.observedResume.value() < snapshot_.resumeEpoch.value());
}

PlayerResult PlayerService::acceptStart(const PlaybackStarted& start, domain::SteadyTimePoint now) {
    if (const auto* known = knownStart()) {
        if (!sameStart(start, *known)) {
            return invalidArgument(snapshot_, "player.conflicting_output_start");
        }
        return snapshot_; /* Same physical start, not a second control or publication. */
    }
    if (auto rejected = validateStart(start, now)) {
        return std::move(*rejected);
    }
    const auto oldDuration = snapshot_.durationMs;
    recordStart(start, now);
    if (bufferingObserved_ && canPublishPendingStart()) {
        return publishStart();
    }
    if (auto ended = settlePendingDrain()) {
        return std::move(*ended); /* Start and EOF suffice for terminal settlement, not for entering Playing. */
    }
    if (snapshot_.intent == PlaybackIntent::Pause && !snapshot_.pipelineRetained) {
        /* The producer's expired budget cannot suppress a new pause against physically running output. */
        requestOutputPause();
        commitChange();
    } else if (snapshot_.durationMs != oldDuration || snapshot_.canSeek != seekAvailable()) {
        commitChange();
    }
    return snapshot_;
}

std::optional<PlayerResult> PlayerService::validateStart(const PlaybackStarted& start, domain::SteadyTimePoint now) {
    if (start.startedAt > now) {
        return invalidArgument(snapshot_, "player.playback_started_in_future");
    }
    if (start.observedResume.value() > snapshot_.resumeEpoch.value()) {
        return invalidArgument(snapshot_, "player.unissued_resume_epoch");
    }
    if (const auto& pending = snapshot_.pendingSourceSwitch) {
        if (!pending->verified) {
            return invalidState(snapshot_, "player.source_switch_not_prepared");
        }
        const auto* permit = std::get_if<SourceSwitchPermit>(&start.evidence);
        if (!permit || !authorized(*pending, *permit, start.startedAt)) {
            return invalidState(snapshot_, "player.source_switch_not_authorized");
        }
        if (start.source != pending->verified->source || start.startPositionMs != pending->targetPositionMs) {
            return failSource(domain::ErrorCode::ResolveFailed, "player.source_switch_start_mismatch", pending->target);
        }
    } else if (pendingSeekTargetMs_) {
        if (start.source && start.source->id == snapshot_.source && !start.source->seekable) {
            return failSource(domain::ErrorCode::Unsupported, "player.seek_unsupported", snapshot_.source);
        }
        const auto* landing = std::get_if<SeekLanding>(&start.evidence);
        if (!landing || !start.source || start.source->id != snapshot_.source ||
            landing->targetPositionMs != *pendingSeekTargetMs_ || start.startPositionMs < *pendingSeekTargetMs_) {
            return failSource(domain::ErrorCode::DecodeFailed, "player.seek_unconfirmed", snapshot_.source);
        }
    } else {
        if (!std::holds_alternative<std::monostate>(start.evidence)) {
            return invalidState(snapshot_, "player.unexpected_start_evidence");
        }
        if (start.source && snapshot_.source && start.source->id != *snapshot_.source) {
            return invalidArgument(snapshot_, "player.unexpected_start_source");
        }
    }

    return std::nullopt;
}

void PlayerService::recordStart(const PlaybackStarted& start, domain::SteadyTimePoint receivedAt) noexcept {
    pendingOutputStart_ = StagedStart{start, activeContext(start.context, receivedAt)};
    pendingSeekTargetMs_.reset(); /* This seek landed; later steps are relative to the actual output. */
    lastClockSampleAt_        = start.startedAt;
    confirmedPositionFloorMs_ = start.startPositionMs;
    lastAudibleOrSavedMs_     = observedPosition(start.startPositionMs);
}

void PlayerService::installPendingStart() noexcept {
    if (!pendingOutputStart_) {
        return;
    }
    outputAnchor_ = std::move(pendingOutputStart_->start);
    pendingOutputStart_.reset();
    discardPendingNavigation();
    if (outputAnchor_->source) {
        bindSource(*outputAnchor_->source);
    }
    snapshot_.atConfirmedEnd = false;
    lastAudibleOrSavedMs_    = observedPosition(lastAudibleOrSavedMs_);
    snapshot_.positionMs     = lastAudibleOrSavedMs_;
}

std::optional<PlayerResult> PlayerService::settlePendingDrain() {
    const auto* start = knownStart();
    if (!start || !pendingOutputDrain_) {
        return std::nullopt;
    }
    const auto drain = std::exchange(pendingOutputDrain_, std::nullopt);
    if ((drain->start && *drain->start != start->reference()) || !coversCurrentOutput(drain->finalClock)) {
        return std::nullopt; /* An early drain cannot invalidate the real start. */
    }
    installPendingStart();
    return finishOutputDrain(*drain);
}

PlayerResult PlayerService::publishStart() {
    installPendingStart();
    if (auto settled = settlePendingDrain()) {
        return std::move(*settled);
    }
    const bool firstOutput     = !snapshot_.pipelineRetained;
    snapshot_.pipelineRetained = true;
    if (snapshot_.intent == PlaybackIntent::Play) {
        applyPlayIntent();
    } else {
        snapshot_.state = PlaybackState::Paused;
        if (firstOutput) {
            requestOutputPause();
        }
    }
    commitChange();
    return snapshot_;
}

void PlayerService::bindSource(PlaybackSource source) noexcept {
    if (snapshot_.source != source.id) {
        snapshot_.durationMs       = item_->durationMs;
        snapshot_.durationMeasured = false;
    }
    item_->source    = source;
    snapshot_.source = source.id;
}

void PlayerService::discardShortDurationHint(std::uint32_t positionMs) noexcept {
    if (!snapshot_.durationMeasured && snapshot_.durationMs && positionMs > *snapshot_.durationMs) {
        snapshot_.durationMs.reset();
    }
}

std::uint32_t PlayerService::observedPosition(std::uint32_t positionMs) noexcept {
    if (pendingOutputStart_ && pendingOutputStart_->start.source &&
        pendingOutputStart_->start.source->id != snapshot_.source) {
        return positionMs; /* Do not apply a staged source's evidence to the previous binding's duration. */
    }
    discardShortDurationHint(positionMs);
    return clampToDuration(positionMs, snapshot_.durationMs);
}

PlayerResult PlayerService::acceptEnd(const PlaybackDrain& drain, domain::SteadyTimePoint now) {
    if (const auto* output = std::get_if<DrainedOutput>(&drain)) {
        return acceptOutputDrain(*output, now);
    }
    const auto& landing = std::get<DrainedSeekEnd>(drain);
    if (knownStart()) {
        return invalidState(snapshot_, "player.unexpected_seek_end");
    }
    const auto& pending = snapshot_.pendingSourceSwitch;
    if (const auto& confirmation = landing.switchConfirmation) {
        if (confirmation->confirmedAt > now) {
            return invalidArgument(snapshot_, "player.switch_end_in_future");
        }
        if (!pending || !authorized(*pending, confirmation->permit, confirmation->confirmedAt)) {
            return invalidState(snapshot_, "player.source_switch_not_authorized");
        }
    } else if (pending) {
        return invalidState(snapshot_, "player.source_switch_not_authorized");
    }
    const auto source = pending ? pending->target : snapshot_.source;
    const auto target = pending ? pending->targetPositionMs : pendingSeekTargetMs_.value_or(lastAudibleOrSavedMs_);
    if (landing.source != source || landing.targetPositionMs != target || landing.endPositionMs != target ||
        (pending && pending->mode != SwitchStartMode::FromCurrentPosition)) {
        return pending ? failSource(domain::ErrorCode::ResolveFailed, "player.source_switch_end_mismatch", source)
                       : failSource(domain::ErrorCode::DecodeFailed, "player.seek_end_unconfirmed", source);
    }
    return finishDrain(landing.endPositionMs, pending ? std::optional{pending->verified->source} : std::nullopt);
}

PlayerResult PlayerService::acceptOutputDrain(const DrainedOutput& output, domain::SteadyTimePoint now) {
    const auto& ref   = output.start;
    const auto& clock = output.finalClock;
    if (!validOutputClock(clock, snapshot_, now)) {
        return invalidArgument(snapshot_, "player.invalid_drain_clock");
    }
    if (ref && ref->startedAt > now) {
        return invalidArgument(snapshot_, "player.drain_start_in_future");
    }
    if (ref && ref->observedResume.value() > snapshot_.resumeEpoch.value()) {
        return invalidArgument(snapshot_, "player.unissued_resume_epoch");
    }
    if (ref && clock.sampledAt < ref->startedAt) {
        return invalidArgument(snapshot_, "player.drain_clock_before_start");
    }
    if (const auto* start = knownStart()) {
        if (ref && *ref != start->reference()) {
            return invalidArgument(snapshot_, "player.drain_start_mismatch");
        }
        if (!coversCurrentOutput(clock)) {
            return invalidArgument(snapshot_, "player.stale_drain_clock");
        }
        installPendingStart();
        return finishOutputDrain(output);
    }

    /* Only one start can anchor a generation. Navigation additionally requires evidence captured at that output. */
    if (const auto& pending = snapshot_.pendingSourceSwitch) {
        const auto* permit = ref ? std::get_if<SourceSwitchPermit>(&ref->evidence) : nullptr;
        if (!permit || !authorized(*pending, *permit, ref->startedAt)) {
            return invalidState(snapshot_, "player.source_switch_not_authorized");
        }
    } else if (pendingSeekTargetMs_) {
        const auto* seek = ref ? std::get_if<SeekLanding>(&ref->evidence) : nullptr;
        if (!seek || seek->targetPositionMs != *pendingSeekTargetMs_) {
            return invalidState(snapshot_, "player.unconfirmed_seek_drain");
        }
    } else if (ref && !std::holds_alternative<std::monostate>(ref->evidence)) {
        return invalidState(snapshot_, "player.unexpected_start_evidence");
    }
    if (pendingOutputDrain_ && *pendingOutputDrain_ != output) {
        return invalidArgument(snapshot_, "player.conflicting_output_drain");
    }
    pendingOutputDrain_ = output;
    return snapshot_; /* No public change or consumed ACK until PlaybackStarted itself validates. */
}

PlayerResult PlayerService::finishOutputDrain(const DrainedOutput& output) {
    if (auto rejected = applyFinalClock(output.finalClock, output.finalClock.positionMs)) {
        return std::move(*rejected);
    }
    return finishDrain(output.endPositionMs);
}

bool PlayerService::coversCurrentOutput(const audio::AudioClockSnapshot& clock) const noexcept {
    return coversCheckpoint(clock, lastClockSampleAt_, confirmedPositionFloorMs_) &&
           clock.positionMs >= lastAudibleOrSavedMs_;
}

std::optional<PlayerResult> PlayerService::applyFinalClock(const audio::AudioClockSnapshot& clock,
                                                           std::uint32_t                    navigationMs) {
    if (snapshot_.durationMeasured && clock.confirmedPositionMs > *snapshot_.durationMs) {
        /* Use the same measured bound as a periodic sample, even if the terminal event arrived first. Not EOF. */
        lastAudibleOrSavedMs_ = *snapshot_.durationMs;
        return failSource(domain::ErrorCode::DecodeFailed, "player.conflicting_source_end", snapshot_.source);
    }
    lastClockSampleAt_        = clock.sampledAt;
    confirmedPositionFloorMs_ = clock.confirmedPositionMs;
    /* The monotonic display can disprove a catalog hint even when the restart uses a lower exact frame count. */
    discardShortDurationHint(clock.positionMs);
    lastAudibleOrSavedMs_ = clampToDuration(navigationMs, snapshot_.durationMs);
    return std::nullopt;
}

PlayerResult PlayerService::finishDrain(std::optional<std::uint32_t>  measuredEnd,
                                        std::optional<PlaybackSource> candidate) {
    const auto source = candidate ? std::optional{candidate->id} : snapshot_.source;
    if (snapshot_.durationMeasured && source == snapshot_.source && measuredEnd &&
        measuredEnd != snapshot_.durationMs) {
        return failSource(candidate ? domain::ErrorCode::ResolveFailed : domain::ErrorCode::DecodeFailed,
                          "player.conflicting_source_end", source);
    }
    if (candidate) {
        bindSource(*candidate); /* A different candidate is not subject to the previous source's measured end. */
        snapshot_.pendingSourceSwitch.reset();
    }
    /* A measured drain can correct latency-based projections, but not contradict a confirmed frame. */
    if (hasClockAnchor() && measuredEnd && *measuredEnd < confirmedPositionFloorMs_) {
        measuredEnd.reset();
    }
    if (measuredEnd) {
        if (snapshot_.source) {
            snapshot_.durationMs       = measuredEnd;
            snapshot_.durationMeasured = true;
        } else if (snapshot_.durationMs != measuredEnd) {
            /* Use this output's final position, but do not cache a source duration without a source ID. */
            snapshot_.durationMs.reset();
        }
    }
    /* Compute before freeing the clock. A frozen display can lag real frames; neither is a duration measurement. */
    const auto savedEnd =
        measuredEnd.value_or(snapshot_.durationMeasured ? *snapshot_.durationMs : lastAudibleOrSavedMs_);
    if (snapshot_.intent == PlaybackIntent::Pause) {
        releasePipeline();
        discardPendingNavigation();
        snapshot_.state = PlaybackState::Paused;
        /* An EOF without a measured timestamp is still terminal; do not promote a catalog hint to an actual landing. */
        snapshot_.positionMs     = savedEnd;
        lastAudibleOrSavedMs_    = savedEnd;
        snapshot_.atConfirmedEnd = true;
    } else {
        stopPlayback(); /* Single-item natural end, whether or not a first frame existed. */
    }
    commitChange();
    return snapshot_;
}

void PlayerService::applyPlayIntent() noexcept {
    /* An anchor and a reusable output are independent prerequisites. Keep other preparation phases intact. */
    if (hasClockAnchor()) {
        snapshot_.state = snapshot_.pendingPauseRequest ? PlaybackState::Buffering : PlaybackState::Playing;
        if (snapshot_.state == PlaybackState::Playing) {
            snapshot_.positionMs = lastAudibleOrSavedMs_;
        }
    } else if (snapshot_.state == PlaybackState::Paused) {
        snapshot_.state = PlaybackState::Buffering;
    }
}

PlayerResult PlayerService::resumeCurrentAttempt() {
    /* Read before mutation; a queued pre-resume estimate must not move the display after resume. */
    const auto resumedAt    = clock_();
    lastResumeAt_           = resumedAt;
    snapshot_.resumeEpoch   = ResumeEpoch{snapshot_.resumeEpoch.value() + 1};
    displayAfter_           = std::max(displayAfter_, resumedAt);
    snapshot_.intent        = PlaybackIntent::Play;
    snapshot_.userInitiated = true;
    if (bufferingObserved_ && pendingOutputStart_) {
        return publishStart(); /* The validated physical start already predates this new command. */
    }
    applyPlayIntent();
    commitChange();
    return snapshot_;
}

PlayerResult PlayerService::acceptPause(const PlaybackPaused& pause, domain::SteadyTimePoint now) {
    if (!isActiveState(snapshot_.state)) {
        return invalidState(snapshot_, "player.playback_paused_invalid_state");
    }
    if (pause.request && pause.request != snapshot_.pendingPauseRequest) {
        return snapshot_; /* A receipt cannot act on behalf of another request. */
    }
    const auto& [output, interruption] = pause.result;
    if (!pause.request && !interruption) {
        return invalidArgument(snapshot_, "player.pause_result_without_cause");
    }
    if (interruption && interruption->observedResume.value() > snapshot_.resumeEpoch.value()) {
        return invalidArgument(snapshot_, "player.unissued_resume_epoch");
    }
    const bool fresh = interruption && (!lastDeviceInterruption_ || interruption->sequence > *lastDeviceInterruption_);
    if (!pause.request && !fresh) {
        return snapshot_;
    }
    /* A previously observed device notification cannot change intent again. A matching receipt must
     * still complete its own control, even when it carries that same observation. */
    const bool interrupted = fresh && interruption->observedResume == snapshot_.resumeEpoch;
    if (const auto* drain = std::get_if<PlaybackDrain>(&output)) {
        return acceptEnd(*drain, now); /* Terminal facts take precedence over either pause cause. */
    }
    if (const auto* failure = std::get_if<PlaybackFailure>(&output)) {
        return acceptFailure(*failure, now);
    }
    if (const auto* release = std::get_if<ReleasedOutput>(&output)) {
        return acceptRelease(*release, interrupted, now);
    }

    /* Retained output. Record even an old-epoch interruption for deduplication, not for changing intent. */
    if (fresh) {
        lastDeviceInterruption_ = interruption->sequence;
    }
    if (!pause.request && (!interrupted || (snapshot_.state == PlaybackState::Paused && snapshot_.pipelineRetained))) {
        return snapshot_;
    }
    if (pause.request) {
        snapshot_.pendingPauseRequest.reset();
    }
    if (interrupted) {
        snapshot_.intent = PlaybackIntent::Pause;
    }
    snapshot_.pipelineRetained = true;
    if (bufferingObserved_ && !snapshot_.pendingPauseRequest && canPublishPendingStart()) {
        installPendingStart(); /* Retention alone does not grant Play to expired work. */
    }
    if (snapshot_.intent == PlaybackIntent::Play) {
        displayAfter_ = std::max(displayAfter_, now);
        applyPlayIntent();
    } else {
        snapshot_.state = PlaybackState::Paused;
    }
    commitChange();
    return snapshot_;
}

std::optional<PlayerResult> PlayerService::reconcileTeardown(const std::optional<OutputCheckpoint>& checkpoint,
                                                             domain::SteadyTimePoint                now) {
    const auto* known = knownStart();
    if (!checkpoint) {
        if (known) {
            return invalidArgument(snapshot_, "player.missing_teardown_checkpoint");
        }
        return std::nullopt; /* The output was released or failed before it started. */
    }
    const auto& [start, clock] = *checkpoint;
    if (!matchesAttempt(snapshot_, start.context)) {
        return invalidArgument(snapshot_, "player.teardown_start_context_mismatch");
    }
    if (known && !sameStart(start, *known)) {
        return invalidArgument(snapshot_, "player.teardown_start_mismatch");
    }
    if (!validOutputClock(clock, snapshot_, now) || !coversCheckpoint(clock, start.startedAt, start.startPositionMs) ||
        (known && !coversCurrentOutput(clock))) {
        return invalidArgument(snapshot_, "player.invalid_teardown_clock");
    }
    if (!known) {
        if (auto rejected = validateStart(start, now)) {
            return rejected;
        }
        recordStart(start, now);
    }
    installPendingStart();
    if (auto rejected = applyFinalClock(clock, clock.restartPositionMs())) {
        return rejected;
    }
    return settlePendingDrain();
}

PlayerResult PlayerService::acceptRelease(const ReleasedOutput& release, bool interrupted,
                                          domain::SteadyTimePoint now) {
    if (auto settled = reconcileTeardown(release.checkpoint, now)) {
        return std::move(*settled);
    }
    if (interrupted) {
        snapshot_.intent = PlaybackIntent::Pause;
        discardPendingNavigation(); /* Cancel only what had not actually started before the device was lost. */
    }
    releasePipeline();
    if (snapshot_.intent == PlaybackIntent::Play) {
        beginAttempt();
    } else {
        snapshot_.state      = PlaybackState::Paused;
        snapshot_.positionMs = pendingSeekTargetMs_.value_or(lastAudibleOrSavedMs_);
    }
    commitChange();
    return snapshot_;
}

PlayerResult PlayerService::acceptFailure(const PlaybackFailure& failure, domain::SteadyTimePoint now) {
    if (auto settled = reconcileTeardown(failure.checkpoint, now)) {
        return std::move(*settled);
    }
    return failPlayback(failure.error, failure.sourceSeekable);
}

PlayerResult PlayerService::failPlayback(domain::ServiceError error, std::optional<bool> sourceSeekable) {
    if (error.source && error.source == snapshot_.source && !snapshot_.pendingSourceSwitch) {
        if (sourceSeekable.has_value()) {
            item_->source->seekable = *sourceSeekable;
        } else if (pendingSeekTargetMs_ && error.code == domain::ErrorCode::Unsupported) {
            /* Source-scoped seek refusal without a fresh capability: require reconfirmation on retry. */
            item_->source->seekable = false;
        }
    }
    snapshot_.positionMs       = lastAudibleOrSavedMs_;
    snapshot_.state            = PlaybackState::Failed;
    snapshot_.error            = std::move(error);
    snapshot_.pipelineRetained = false;
    operationCancellation_.cancel();
    operationDeadline_ = domain::SteadyTimePoint::max();
    resetOutputObservations();
    discardPendingNavigation();
    snapshot_.pendingPauseRequest.reset();
    commitChange();
    return snapshot_;
}

PlayerResult PlayerService::failSource(domain::ErrorCode code, const char* messageKey,
                                       std::optional<domain::SourceId> source) {
    return failPlayback({.code        = code,
                         .messageKey  = messageKey,
                         .source      = source,
                         .operation   = snapshot_.operation,
                         .safeDetails = {}});
}

bool PlayerService::seekAvailable() const noexcept {
    const bool seekAllowed = snapshot_.state == PlaybackState::Buffering || snapshot_.state == PlaybackState::Playing ||
                             snapshot_.state == PlaybackState::Paused || snapshot_.state == PlaybackState::Seeking;
    if (!seekAllowed || !item_ || !item_->source || snapshot_.pendingSourceSwitch) {
        return false;
    }
    if (pendingOutputStart_ && pendingOutputStart_->start.source) {
        const auto& source = *pendingOutputStart_->start.source;
        return source.id == snapshot_.source && source.seekable;
    }
    return item_->source->seekable;
}

void PlayerService::refreshCapabilities() noexcept {
    snapshot_.canPlay       = item_.has_value() && snapshot_.state != PlaybackState::Ended;
    snapshot_.canSeek       = seekAvailable();
    snapshot_.canGoNext     = false;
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

void PlayerService::releasePipeline() noexcept {
    operationCancellation_.cancel();
    operationDeadline_ = domain::SteadyTimePoint::max();
    snapshot_.operation.reset();
    snapshot_.session.reset();
    snapshot_.pendingPauseRequest.reset();
    resetOutputObservations();
    if (snapshot_.pendingSourceSwitch) {
        snapshot_.pendingSourceSwitch->verified.reset(); /* Never reuse a permit for a released pipeline. */
    }
    snapshot_.pipelineRetained = false;
    snapshot_.bufferedMs       = 0;
}

void PlayerService::stopPlayback() noexcept {
    releasePipeline();
    discardPendingNavigation();
    snapshot_.atConfirmedEnd = false;
    ++snapshot_.generation;
    snapshot_.state       = PlaybackState::Stopped;
    snapshot_.intent      = PlaybackIntent::Pause;
    snapshot_.positionMs  = 0;
    lastAudibleOrSavedMs_ = 0;
}

void PlayerService::discardPendingNavigation() noexcept {
    snapshot_.pendingSourceSwitch.reset();
    pendingSeekTargetMs_.reset();
}

void PlayerService::resetOutputObservations() noexcept {
    bufferingObserved_ = false;
    lastResumeAt_.reset();
    pendingOutputStart_.reset();
    outputAnchor_.reset();
    pendingOutputDrain_.reset();
    snapshot_.resumeEpoch = ResumeEpoch{0};
    lastDeviceInterruption_.reset();
    confirmedPositionFloorMs_ = 0;
    lastClockSampleAt_        = domain::SteadyTimePoint::min();
    displayAfter_             = domain::SteadyTimePoint::min();
}

void PlayerService::commitChange() noexcept {
    refreshCapabilities();
    ++snapshot_.revision;
}

} /* namespace toneferry::core::application */
