#include "toneferry/core/application/player_contract.hpp"

#include "toneferry/core/audio/audio_output.hpp"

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

bool validEdition(const PlaybackSource& source) noexcept {
    return !source.edition.previewEndMs ||
           (source.edition.extent == domain::MediaExtent::Preview && *source.edition.previewEndMs != 0);
}

bool playableEdition(const PlaybackSource& source) noexcept {
    /* ID-only legacy receipts may lack coverage metadata. A structured choice is not a legacy asset. */
    return validEdition(source) &&
           (source.edition.extent == domain::MediaExtent::FullTrack ||
            source.edition.extent == domain::MediaExtent::Preview || source.edition == domain::MediaEdition{});
}

std::optional<PlaybackSource> legacyIdentity(const std::optional<PlaybackSource>& hint) noexcept {
    if (!hint || hint->edition != domain::MediaEdition{})
        return std::nullopt;
    /* No binding on the event: preserve routing/capability only, never a catalogue quality claim. */
    return PlaybackSource{hint->id, hint->seekable};
}

bool wholeTimeline(const PlaybackSource& source, bool legacyWholeAssetsVerified) noexcept {
    return source.edition.extent == domain::MediaExtent::FullTrack ||
           (legacyWholeAssetsVerified && source.edition == domain::MediaEdition{} &&
            source.quality == domain::MediaQuality::Unknown);
}

/* Across process boundaries require a reproducible content/clip version, not just a source or quality tier. */
bool persistablePosition(const domain::MediaEdition& edition, std::uint32_t ms) noexcept {
    if (!ms || !edition.version)
        return false;
    if (edition.extent == domain::MediaExtent::FullTrack)
        return !edition.previewEndMs;
    return edition.extent == domain::MediaExtent::Preview && edition.previewEndMs && ms <= *edition.previewEndMs;
}

bool validCheckpointFor(const SavedPlaybackPosition& saved, const PlaybackItem& item) noexcept {
    return saved.item == item.queueItem && saved.track == item.track &&
           persistablePosition(saved.edition, saved.positionMs);
}

std::optional<std::uint32_t> durationHint(const PlaybackItem&                  item,
                                          const std::optional<PlaybackSource>& source) noexcept {
    return source && source->edition.extent == domain::MediaExtent::Preview ? source->edition.previewEndMs
                                                                            : item.durationMs;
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
           clock.sampledPositionMs <= clock.positionMs && clock.lastExactFrames <= clock.renderedFrames &&
           (!clock.exactFrameCount || clock.sampledPositionMs == clock.confirmedPositionMs) &&
           (!clock.precise || (clock.exactFrameCount && clock.positionMs == clock.confirmedPositionMs));
}

bool coversCheckpoint(const audio::AudioClockSnapshot& clock, domain::SteadyTimePoint sampledAt,
                      std::uint32_t confirmedMs) noexcept {
    return clock.sampledAt >= sampledAt && clock.confirmedPositionMs >= confirmedMs;
}

bool matchesWindowRate(const audio::AudioClockSnapshot&                clock,
                       const std::optional<audio::PreviewFrameWindow>& window) noexcept {
    return !window || clock.sampleRate == window->sampleRate();
}

} /* namespace */

std::optional<SavedPlaybackPosition> PlayerService::savedPosition() const noexcept {
    if (restoreCheckpoint_ && !knownStart())
        return restoreCheckpoint_;
    if (!item_ || !recovery_.timeline || recovery_.timeline->legacyHint)
        return std::nullopt;
    const auto& media = recovery_.timeline->source;
    if (!persistablePosition(media.edition, recovery_.positionMs))
        return std::nullopt;
    return SavedPlaybackPosition{item_->queueItem, item_->track, media.id, media.edition, recovery_.positionMs};
}

std::optional<RestoreSeekTarget> PlayerService::restoreSeekTarget(const PlaybackEventContext& context) const {
    if (!restoreRequest_ || !pendingSeek_ || !matchesAttempt(snapshot_, context) || !activeContext(context, clock_()))
        return std::nullopt;
    return RestoreSeekTarget{*resolvedThisAttempt_, pendingSeek_->positionMs, *restoreRequest_};
}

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
                    const bool freshSelection =
                        (snapshot_.state == PlaybackState::Stopped || snapshot_.state == PlaybackState::Failed) &&
                        recovery_.positionMs == 0;
                    if (freshSelection && recovery_.timeline) {
                        recovery_ = {};
                        restoreUncommittedDuration();
                    }
                    beginAttempt();
                    snapshot_.intent = PlaybackIntent::Play;
                }
                snapshot_.userInitiated = true;
                commitChange();
                return snapshot_;
            } else if constexpr (std::same_as<Command, LoadCommand>) {
                return loadItem(value.item, value.playImmediately ? PlaybackState::Resolving : PlaybackState::Stopped,
                                value.exactVariant);
            } else if constexpr (std::same_as<Command, RestoreItemCommand>) {
                if (snapshot_.state != PlaybackState::Idle)
                    return invalidState(snapshot_, "player.restore_requires_idle");
                return loadItem(value.item, PlaybackState::Paused, std::nullopt, value.checkpoint);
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
                return seekTo(value.positionMs);
            } else if constexpr (std::same_as<Command, SeekByCommand>) {
                if (!snapshot_.canSeek) {
                    return invalidState(snapshot_, "player.seek_unavailable");
                }
                const bool atEnd = snapshot_.atConfirmedEnd && !pendingOutputStart_;
                if (value.offsetMs > 0 && atEnd) {
                    return snapshot_; /* EOF has no successor even when the terminal position was not measured. */
                }
                /* Bound the delta before adding, including INT64_MIN and INT64_MAX. */
                const std::int64_t base  = navigationPosition().positionMs;
                const std::int64_t end   = seekDuration().value_or(std::numeric_limits<std::uint32_t>::max());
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

PlayerResult PlayerService::loadItem(const PlaybackItem& item, PlaybackState initialState,
                                     std::optional<domain::VariantId>     exactVariant,
                                     std::optional<SavedPlaybackPosition> checkpoint) {
    if (item.source && !validEdition(*item.source))
        return invalidArgument(snapshot_, "player.invalid_preview_range");
    if (exactVariant &&
        (!item.source || (item.source->edition.variant && item.source->edition.variant != exactVariant) ||
         item.source->edition.extent == domain::MediaExtent::Preview))
        return invalidArgument(snapshot_, "player.load_variant_mismatch");
    if (item.durationMs && *item.durationMs == 0)
        return invalidArgument(snapshot_, "player.invalid_duration");
    if (checkpoint && !validCheckpointFor(*checkpoint, item))
        return invalidArgument(snapshot_, "player.invalid_restore_checkpoint");

    const bool playImmediately = initialState == PlaybackState::Resolving;
    operationCancellation_.cancel();
    item_ = item;
    snapshot_.activeBinding.reset();
    snapshot_.source   = item.source ? std::optional{item.source->id} : std::nullopt;
    restoreCheckpoint_ = checkpoint;
    recovery_          = {checkpoint ? checkpoint->positionMs : 0U, std::nullopt};
    requestedSource_   = snapshot_.source;
    exactVariant_      = exactVariant;
    discardPendingNavigation();
    snapshot_.atConfirmedEnd = false;
    snapshot_.pendingPauseRequest.reset();
    resetAttemptObservations();
    const bool invalidatesSession = snapshot_.session.has_value() || snapshot_.state != PlaybackState::Idle;
    snapshot_.session.reset();
    snapshot_.operation.reset();
    if (invalidatesSession)
        ++snapshot_.generation;
    snapshot_.currentItem = item.queueItem;
    snapshot_.track       = item.track;
    restoreUncommittedDuration();
    snapshot_.durationMeasured = false;
    snapshot_.positionMs       = recovery_.positionMs;
    snapshot_.bufferedMs       = 0;
    snapshot_.error.reset();
    snapshot_.intent        = playImmediately ? PlaybackIntent::Play : PlaybackIntent::Pause;
    snapshot_.state         = initialState;
    snapshot_.userInitiated = playImmediately;
    if (playImmediately) {
        snapshot_.operation = domain::OperationId{domain::Uuid::randomV4()};
        snapshot_.session   = domain::PlaybackSessionId{domain::Uuid::randomV4()};
        if (snapshot_.generation == 0)
            snapshot_.generation = 1;
    }
    snapshot_.pipelineRetained = false;
    operationCancellation_     = domain::CancellationToken{};
    operationDeadline_         = domain::SteadyTimePoint::max();
    commitChange();
    return snapshot_;
}

bool PlayerService::awaitingRestoreResolution() const noexcept {
    return restoreCheckpoint_ && !snapshot_.pendingSourceSwitch && !restoreRequest_;
}

/* A release discards the physical attempt, not the user's uncompleted navigation. */
void PlayerService::beginAttempt() {
    domain::CancellationToken nextCancellation;
    operationCancellation_.cancel();
    snapshot_.pendingPauseRequest.reset();
    resetAttemptObservations();
    /* Unattributed legacy output may report progress, but another input cannot inherit it. */
    if (!recovery_.timeline && !restoreCheckpoint_)
        recovery_.positionMs = 0;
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
    snapshot_.state            = snapshot_.pendingSourceSwitch                  ? PlaybackState::Switching
                                 : pendingSeek_ && !awaitingRestoreResolution() ? PlaybackState::Seeking
                                                                                : PlaybackState::Resolving;
    snapshot_.positionMs       = navigationPosition().positionMs;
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

std::optional<std::uint32_t> PlayerService::seekDuration() const noexcept {
    /* A physical start can precede its buffering notification. Do not publish it just to bound a step. */
    if (pendingOutputStart_ && pendingOutputStart_->start.source) {
        const auto& source = *pendingOutputStart_->start.source;
        if (!item_->source || !source.sameMedia(*item_->source)) {
            const auto hint = durationHint(*item_, source);
            if (source.edition.extent != domain::MediaExtent::Preview && hint && recovery_.positionMs > *hint)
                return std::nullopt; /* Output on this edition already disproved its catalogue duration. */
            return hint;
        }
    }
    return snapshot_.durationMs;
}

PlayerResult PlayerService::seekTo(std::uint32_t targetMs) {
    if (!snapshot_.canSeek) {
        return invalidState(snapshot_, "player.seek_unavailable");
    }
    targetMs            = clampToDuration(targetMs, seekDuration());
    const bool released = snapshot_.state == PlaybackState::Paused && !snapshot_.session;
    if (released) {
        const bool sameEnd = snapshot_.durationMeasured && snapshot_.durationMs == targetMs;
        if (!pendingSeek_ && targetMs == recovery_.positionMs && (!snapshot_.atConfirmedEnd || sameEnd)) {
            return snapshot_;
        }
    } else {
        installPendingStart(); /* A superseding seek keeps the already landed binding and recovery position. */
    }
    const auto origin = seekOrigin(); /* Freeze the meaning of targetMs before invalidating the attempt. */
    discardPendingNavigation();
    if (origin)
        targetMs = clampToDuration(targetMs, origin->source.edition.previewEndMs);
    if (released) {
        recovery_ = {targetMs, origin};
        restoreUncommittedDuration();
    } else {
        pendingSeek_ = MediaPosition{targetMs, origin};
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
    if (pending && pending->target == command.target && pending->mode == command.mode &&
        pending->exactVariant == command.exactVariant) {
        return snapshot_;
    }
    const bool retry = snapshot_.state == PlaybackState::Failed;
    installPendingStart();
    discardPendingNavigation();
    snapshot_.pendingSourceSwitch = PendingSourceSwitch{
        command.target, command.mode, command.mode == SwitchStartMode::FromStart ? 0U : recovery_.positionMs,
        std::nullopt, command.exactVariant};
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
            } else if constexpr (std::same_as<Event, SourceResolved>) {
                return acceptResolution(value.source);
            } else if constexpr (std::same_as<Event, SourceSwitchPrepared>) {
                auto& pending = snapshot_.pendingSourceSwitch;
                if (!pending) {
                    return snapshot_;
                }
                if (!playableEdition(value.source) || value.track != snapshot_.track ||
                    value.source.id != pending->target || value.startPositionMs != pending->targetPositionMs ||
                    (pending->exactVariant && (value.source.edition.variant != pending->exactVariant ||
                                               value.source.edition.extent != domain::MediaExtent::FullTrack)) ||
                    (pending->verified && value.source != pending->verified->source) ||
                    (pending->mode == SwitchStartMode::FromCurrentPosition &&
                     (!value.source.seekable || !value.timelineAligned ||
                      !wholeTimeline(value.source, value.legacyWholeAssetsVerified) || !recovery_.timeline ||
                      recovery_.timeline->legacyHint ||
                      !wholeTimeline(recovery_.timeline->source, value.legacyWholeAssetsVerified)))) {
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
                const auto* start  = knownStart();
                if (!start || !validOutputClock(sample, snapshot_, now) ||
                    !matchesWindowRate(sample, start->previewWindow) || sample.sampledAt <= lastClockSampleAt_) {
                    return snapshot_;
                }
                if (auto failed = rejectPreviewOverrun(sample))
                    return std::move(*failed);
                /* Update the output's navigation checkpoint even if its public phase is delayed. */
                lastClockSampleAt_        = sample.sampledAt;
                confirmedPositionFloorMs_ = std::max(confirmedPositionFloorMs_, sample.confirmedPositionMs);
                const auto oldDuration    = snapshot_.durationMs;
                const bool audible = snapshot_.intent == PlaybackIntent::Play && !snapshot_.pendingPauseRequest &&
                                     sample.sampledAt > displayAfter_ && (hasClockAnchor() || canPublishPendingStart());
                const auto position  = observedPosition(audible ? sample.positionMs : confirmedPositionFloorMs_);
                recovery_.positionMs = std::max(recovery_.positionMs, position);
                if (audible && snapshot_.state == PlaybackState::Playing &&
                    recovery_.positionMs > snapshot_.positionMs) {
                    snapshot_.positionMs = recovery_.positionMs;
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

PlayerResult PlayerService::acceptResolution(const PlaybackSource& source) {
    if (snapshot_.pendingSourceSwitch || knownStart())
        return invalidArgument(snapshot_, "player.unexpected_resolved_source");
    const bool restoring = awaitingRestoreResolution();
    if (!acceptsResolution(source) ||
        (restoring && (source.id != restoreCheckpoint_->source || source.edition != restoreCheckpoint_->edition))) {
        if (restoring)
            return failSource(domain::ErrorCode::ResolveFailed, "player.restore_media_mismatch", source.id);
        return invalidArgument(snapshot_, "player.unexpected_resolved_source");
    }
    if ((restoring || pendingSeek_) && !source.seekable)
        return failSource(domain::ErrorCode::Unsupported, "player.seek_unsupported", source.id);

    const auto previousDuration = snapshot_.durationMs;
    resolvedThisAttempt_        = source;
    if (restoring) {
        /* This is a saved offset on the verified timeline, not a slider request bounded by catalog duration. */
        restoreRequest_ = RestoreRequestId{domain::Uuid::randomV4()};
        recovery_       = {restoreCheckpoint_->positionMs, SeekTimeline{source}};
        if (!pendingSeek_)
            pendingSeek_ = recovery_;
        if (snapshot_.state == PlaybackState::Resolving)
            snapshot_.state = PlaybackState::Seeking;
    }
    if (pendingSeek_)
        pendingSeek_->timeline = SeekTimeline{source};
    if (recovery_.timeline && recovery_.timeline->legacyHint && recovery_.timeline->accepts(source))
        recovery_.timeline = SeekTimeline{source};
    restoreUncommittedDuration();
    if (restoring || snapshot_.durationMs != previousDuration || snapshot_.canSeek != seekAvailable())
        commitChange();
    return snapshot_;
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
    if (awaitingRestoreResolution())
        return invalidState(snapshot_, "player.restore_not_resolved");
    if (start.source && (!validEdition(*start.source) || (start.source->edition.previewEndMs &&
                                                          start.startPositionMs > *start.source->edition.previewEndMs)))
        return invalidArgument(snapshot_, "player.invalid_preview_range");
    const auto  end    = start.source ? start.source->edition.previewEndMs : std::nullopt;
    const auto& window = start.previewWindow;
    if (window.has_value() != end.has_value() ||
        (window &&
         (window->endMs() != *end || window->startPositionMs() != start.startPositionMs || !window->frameCount())))
        return invalidArgument(snapshot_, "player.invalid_preview_window");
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
    } else if (pendingSeek_) {
        const bool matches = start.source && acceptsResolution(*start.source);
        if (matches && !start.source->seekable) {
            return failSource(domain::ErrorCode::Unsupported, "player.seek_unsupported", start.source->id);
        }
        const auto* landing = std::get_if<SeekLanding>(&start.evidence);
        if (landing && landing->restoreRequest != restoreRequest_)
            return invalidState(snapshot_, "player.restore_request_mismatch");
        if (!landing || !matches || landing->targetPositionMs != pendingSeek_->positionMs ||
            start.startPositionMs < pendingSeek_->positionMs) {
            return failSource(domain::ErrorCode::DecodeFailed, "player.seek_unconfirmed", snapshot_.source);
        }
    } else {
        if (!std::holds_alternative<std::monostate>(start.evidence)) {
            return invalidState(snapshot_, "player.unexpected_start_evidence");
        }
        const auto& timeline = navigationPosition().timeline;
        const auto  legacy   = legacyIdentity(item_->source);
        if ((start.source && !acceptsResolution(*start.source)) ||
            (!start.source && (resolvedThisAttempt_ || exactVariant_ || (item_->source && !legacy) ||
                               (timeline && (!legacy || !timeline->source.sameMedia(*legacy)))))) {
            return invalidArgument(snapshot_, "player.unexpected_start_source");
        }
    }

    return std::nullopt;
}

void PlayerService::recordStart(const PlaybackStarted& start, domain::SteadyTimePoint receivedAt) noexcept {
    pendingOutputStart_ = StagedStart{start, activeContext(start.context, receivedAt)};
    pendingSeek_.reset(); /* This seek landed; later steps are relative to the actual output. */
    lastClockSampleAt_        = start.startedAt;
    confirmedPositionFloorMs_ = start.startPositionMs;
    const auto source         = start.source ? start.source : legacyIdentity(item_->source);
    recovery_ = {observedPosition(start.startPositionMs), source.transform([](auto s) { return SeekTimeline{s}; })};
}

void PlayerService::installPendingStart() noexcept {
    if (!pendingOutputStart_) {
        return;
    }
    outputAnchor_ = std::move(pendingOutputStart_->start);
    pendingOutputStart_.reset();
    if (outputAnchor_->source) {
        bindSource(*outputAnchor_->source);
    } else if (const auto legacy = legacyIdentity(item_->source)) {
        bindSource(*legacy);
    }
    discardPendingNavigation();
    snapshot_.atConfirmedEnd = false;
    recovery_.positionMs     = observedPosition(recovery_.positionMs);
    snapshot_.positionMs     = recovery_.positionMs;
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

std::optional<PlaybackSource> PlayerService::expectedSource() const noexcept {
    if (resolvedThisAttempt_)
        return resolvedThisAttempt_;
    return navigationPosition().timeline.transform([](const SeekTimeline& timeline) { return timeline.source; });
}

bool PlayerService::SeekTimeline::accepts(const PlaybackSource& actual) const noexcept {
    /* Only an ID-only single-asset seek may be enriched on reopen, and only to the same source's whole recording. */
    return source.sameMedia(actual) ||
           (legacyHint && actual.id == source.id && actual.edition.extent == domain::MediaExtent::FullTrack);
}

bool PlayerService::acceptsResolution(const PlaybackSource& source) const noexcept {
    const auto& timeline = navigationPosition().timeline;
    return playableEdition(source) && (!timeline || timeline->accepts(source)) &&
           (!requestedSource_ || source.id == *requestedSource_) &&
           (!exactVariant_ ||
            (source.edition.variant == exactVariant_ && source.edition.extent == domain::MediaExtent::FullTrack)) &&
           (!resolvedThisAttempt_ || source == *resolvedThisAttempt_);
}

void PlayerService::bindSource(PlaybackSource source) noexcept {
    if (restoreCheckpoint_ || !item_->source || !item_->source->sameMedia(source)) {
        snapshot_.durationMs       = durationHint(*item_, source);
        snapshot_.durationMeasured = false;
    }
    if (const auto& switched = snapshot_.pendingSourceSwitch) {
        requestedSource_ = switched->target;
        exactVariant_    = switched->exactVariant;
    }
    restoreRequest_.reset();
    restoreCheckpoint_.reset(); /* The physical start or frameless EOF has replaced the imported checkpoint. */
    recovery_.timeline      = SeekTimeline{source};
    snapshot_.activeBinding = source;
    item_->source           = source;
    snapshot_.source        = source.id;
}

void PlayerService::discardShortDurationHint(std::uint32_t positionMs) noexcept {
    if (!(item_->source && item_->source->edition.extent == domain::MediaExtent::Preview) &&
        !snapshot_.durationMeasured && snapshot_.durationMs && positionMs > *snapshot_.durationMs) {
        snapshot_.durationMs.reset();
    }
}

std::uint32_t PlayerService::observedPosition(std::uint32_t positionMs) noexcept {
    if (const auto* start = knownStart(); start && start->source) {
        positionMs = clampToDuration(positionMs, start->source->edition.previewEndMs);
    }
    if (pendingOutputStart_ && pendingOutputStart_->start.source &&
        (!item_->source || !pendingOutputStart_->start.source->sameMedia(*item_->source))) {
        return positionMs; /* Do not apply a staged source's evidence to the previous binding's duration. */
    }
    discardShortDurationHint(positionMs);
    return clampToDuration(positionMs, snapshot_.durationMs);
}

PlayerResult PlayerService::acceptEnd(const PlaybackDrain& drain, domain::SteadyTimePoint now) {
    if (awaitingRestoreResolution())
        return invalidState(snapshot_, "player.restore_not_resolved");
    if (const auto* output = std::get_if<DrainedOutput>(&drain)) {
        return acceptOutputDrain(*output, now);
    }
    const auto& landing = std::get<DrainedSeekEnd>(drain);
    if (landing.restoreRequest != restoreRequest_)
        return invalidState(snapshot_, "player.restore_request_mismatch");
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
    const auto target   = pending ? pending->targetPositionMs : navigationPosition().positionMs;
    auto       expected = pending ? std::optional{pending->verified->source} : expectedSource();
    /* An ID-only, unlocked legacy seek may land without a first frame. Its hint cannot supply the quality. */
    if (!expected && !exactVariant_)
        expected = legacyIdentity(item_->source);
    const auto source = expected ? std::optional{expected->id} : requestedSource_;
    if (!expected || landing.edition != expected->edition || landing.source != expected->id ||
        landing.targetPositionMs != target || landing.endPositionMs != target ||
        (pending && pending->mode != SwitchStartMode::FromCurrentPosition)) {
        return pending ? failSource(domain::ErrorCode::ResolveFailed, "player.source_switch_end_mismatch", source)
                       : failSource(domain::ErrorCode::DecodeFailed, "player.seek_end_unconfirmed", source);
    }
    return finishDrain(landing.endPositionMs, expected);
}

PlayerResult PlayerService::acceptOutputDrain(const DrainedOutput& output, domain::SteadyTimePoint now) {
    const auto& ref   = output.start;
    const auto& clock = output.finalClock;
    if (!validOutputClock(clock, snapshot_, now) || (ref && !matchesWindowRate(clock, ref->previewWindow))) {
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
    } else if (pendingSeek_) {
        const auto* seek = ref ? std::get_if<SeekLanding>(&ref->evidence) : nullptr;
        if (!seek || seek->restoreRequest != restoreRequest_ || seek->targetPositionMs != pendingSeek_->positionMs) {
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
    const auto* start = knownStart();
    return start && matchesWindowRate(clock, start->previewWindow) &&
           coversCheckpoint(clock, lastClockSampleAt_, confirmedPositionFloorMs_) &&
           clock.positionMs >= recovery_.positionMs;
}

std::optional<PlayerResult> PlayerService::rejectPreviewOverrun(const audio::AudioClockSnapshot& clock) {
    const auto* start = knownStart();
    if (!start || !start->previewWindow)
        return std::nullopt;
    const auto window = *start->previewWindow; /* Installing the staged start invalidates the old anchor. */
    if (clock.confirmedPositionMs <= window.endMs() && clock.confirmedFrameCount() <= window.frameCount())
        return std::nullopt;
    installPendingStart(); /* Attribute the terminal checkpoint to the actual, possibly staged, output. */
    recovery_.positionMs = clampToDuration(window.endMs(), snapshot_.durationMs);
    return failSource(domain::ErrorCode::DecodeFailed, "player.preview_limit_exceeded", snapshot_.source);
}

std::optional<PlayerResult> PlayerService::applyFinalClock(const audio::AudioClockSnapshot& clock,
                                                           std::uint32_t                    navigationMs) {
    if (auto failed = rejectPreviewOverrun(clock))
        return failed;
    if (snapshot_.durationMeasured && clock.confirmedPositionMs > *snapshot_.durationMs) {
        /* Use the same measured bound as a periodic sample, even if the terminal event arrived first. Not EOF. */
        recovery_.positionMs = *snapshot_.durationMs;
        return failSource(domain::ErrorCode::DecodeFailed, "player.conflicting_source_end", snapshot_.source);
    }
    lastClockSampleAt_        = clock.sampledAt;
    confirmedPositionFloorMs_ = clock.confirmedPositionMs;
    /* The monotonic display can disprove a catalog hint even when the restart uses a lower exact frame count. */
    discardShortDurationHint(clock.positionMs);
    recovery_.positionMs = clampToDuration(navigationMs, snapshot_.durationMs);
    return std::nullopt;
}

PlayerResult PlayerService::finishDrain(std::optional<std::uint32_t>  measuredEnd,
                                        std::optional<PlaybackSource> candidate) {
    const auto  source = candidate ? std::optional{candidate->id} : snapshot_.source;
    const auto& actual = candidate ? candidate : item_->source;
    if (measuredEnd && actual && actual->edition.previewEndMs && *measuredEnd > *actual->edition.previewEndMs)
        return failSource(domain::ErrorCode::DecodeFailed, "player.invalid_preview_range", source);
    if (snapshot_.durationMeasured && (!candidate || (item_->source && candidate->sameMedia(*item_->source))) &&
        measuredEnd && measuredEnd != snapshot_.durationMs) {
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
        measuredEnd.value_or(snapshot_.durationMeasured ? *snapshot_.durationMs : recovery_.positionMs);
    if (snapshot_.intent == PlaybackIntent::Pause) {
        releasePipeline();
        discardPendingNavigation();
        snapshot_.state = PlaybackState::Paused;
        /* An EOF without a measured timestamp is still terminal; do not promote a catalog hint to an actual landing. */
        snapshot_.positionMs     = savedEnd;
        recovery_.positionMs     = savedEnd;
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
            snapshot_.positionMs = recovery_.positionMs;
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
    if (!validOutputClock(clock, snapshot_, now) || !matchesWindowRate(clock, start.previewWindow) ||
        !coversCheckpoint(clock, start.startedAt, start.startPositionMs) || (known && !coversCurrentOutput(clock))) {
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
        snapshot_.positionMs = navigationPosition().positionMs;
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
    if (error.source && !snapshot_.pendingSourceSwitch) {
        if (!sourceSeekable && pendingSeek_ && error.code == domain::ErrorCode::Unsupported)
            sourceSeekable = false;
        if (sourceSeekable) {
            if (item_->source && item_->source->id == error.source)
                item_->source->seekable = *sourceSeekable;
            if (recovery_.timeline && recovery_.timeline->source.id == error.source)
                recovery_.timeline->source.seekable = *sourceSeekable;
        }
    }
    snapshot_.positionMs       = recovery_.positionMs;
    snapshot_.state            = PlaybackState::Failed;
    snapshot_.error            = std::move(error);
    snapshot_.pipelineRetained = false;
    operationCancellation_.cancel();
    operationDeadline_ = domain::SteadyTimePoint::max();
    resetAttemptObservations();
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

std::optional<PlayerService::SeekTimeline> PlayerService::seekOrigin() const noexcept {
    if (pendingOutputStart_ && pendingOutputStart_->start.source)
        return SeekTimeline{*pendingOutputStart_->start.source};
    if (resolvedThisAttempt_)
        return SeekTimeline{*resolvedThisAttempt_};
    if (navigationPosition().timeline)
        return navigationPosition().timeline;
    if (!exactVariant_ && item_) {
        if (auto identity = legacyIdentity(item_->source))
            return SeekTimeline{*identity, true};
    }
    return std::nullopt;
}

bool PlayerService::seekAvailable() const noexcept {
    const bool seekAllowed = snapshot_.state == PlaybackState::Buffering || snapshot_.state == PlaybackState::Playing ||
                             snapshot_.state == PlaybackState::Paused || snapshot_.state == PlaybackState::Seeking;
    if (!seekAllowed || !item_ || snapshot_.pendingSourceSwitch || awaitingRestoreResolution())
        return false;
    const auto origin = seekOrigin();
    if (!origin || !origin->source.seekable)
        return false;
    /* Until a replacement is committed the displayed time is on the old media. */
    if (snapshot_.activeBinding && !origin->source.sameMedia(*snapshot_.activeBinding))
        return false;
    return origin->source.edition.extent != domain::MediaExtent::Preview || origin->source.edition.previewEndMs ||
           snapshot_.durationMeasured;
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
    resetAttemptObservations();
    if (snapshot_.pendingSourceSwitch) {
        snapshot_.pendingSourceSwitch->verified.reset(); /* Never reuse a permit for a released pipeline. */
    }
    snapshot_.pipelineRetained = false;
    snapshot_.bufferedMs       = 0;
}

void PlayerService::stopPlayback() noexcept {
    releasePipeline();
    const bool hadTimeline = recovery_.timeline.has_value() || restoreCheckpoint_.has_value();
    restoreCheckpoint_.reset();
    recovery_              = {};
    discardPendingNavigation();
    if (hadTimeline)
        restoreUncommittedDuration();
    snapshot_.atConfirmedEnd = false;
    ++snapshot_.generation;
    snapshot_.state      = PlaybackState::Stopped;
    snapshot_.intent     = PlaybackIntent::Pause;
    snapshot_.positionMs = 0;
}

void PlayerService::discardPendingNavigation() noexcept {
    snapshot_.pendingSourceSwitch.reset();
    if (pendingSeek_) {
        pendingSeek_.reset();
        restoreUncommittedDuration();
    }
}

void PlayerService::restoreUncommittedDuration() noexcept {
    if (snapshot_.activeBinding)
        return;
    if (restoreCheckpoint_) {
        const auto& saved = *restoreCheckpoint_;
        snapshot_.durationMs =
            saved.edition.extent == domain::MediaExtent::Preview ? saved.edition.previewEndMs : item_->durationMs;
        if (snapshot_.durationMs && saved.positionMs > *snapshot_.durationMs)
            snapshot_.durationMs.reset();
        return;
    }
    const auto expected  = expectedSource();
    snapshot_.durationMs = durationHint(*item_, expected ? expected : item_->source);
}

void PlayerService::resetAttemptObservations() noexcept {
    restoreRequest_.reset();
    if (resolvedThisAttempt_ || navigationPosition().timeline) {
        resolvedThisAttempt_.reset();
        restoreUncommittedDuration();
    }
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
