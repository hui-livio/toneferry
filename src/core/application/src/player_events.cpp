module ToneFerry.Core.Application;

import :PlayerTransitions;
import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::application
{
using namespace player_detail;

PlayerResult PlayerService::handle(const PlayerEvent& event)
{
    return std::visit(
        [this]<typename Event>(const Event& value) -> PlayerResult {
            const auto now = clock_();
            if (!matches_attempt(snapshot_, value.context_))
            {
                return snapshot_;
            }
            /* Reject expired work, not the result of a physical operation that already happened. A start
             * is also evidence for teardown; acceptStart gates its publication separately. */
            if constexpr (!(std::same_as<Event, PlaybackPaused> || std::same_as<Event, PlaybackStopped> ||
                            std::same_as<Event, PlaybackEnded> || std::same_as<Event, PlaybackFailed> ||
                            std::same_as<Event, PlaybackStarted>))
            {
                if (!active_context(value.context_, now))
                {
                    return snapshot_;
                }
            }

            const bool pausedBeforeAnchor =
                snapshot_.state_ == PlaybackState::Paused && snapshot_.pipelineRetained_ && !has_clock_anchor();
            if constexpr (std::same_as<Event, ResolutionStarted>)
            {
                if (snapshot_.state_ == PlaybackState::Resolving)
                {
                    return snapshot_;
                }
                return invalid_state(snapshot_, "player.resolution_started_invalid_state");
            }
            else if constexpr (std::same_as<Event, SourceResolved>)
            {
                return accept_resolution(value.source_);
            }
            else if constexpr (std::same_as<Event, SourceSwitchPrepared>)
            {
                auto& pending = snapshot_.pendingSourceSwitch_;
                if (!pending)
                {
                    return snapshot_;
                }
                if (!playable_edition(value.source_) || value.track_ != snapshot_.track_ ||
                    value.source_.id_ != pending->target_ || value.startPositionMs_ != pending->targetPositionMs_ ||
                    (pending->exactVariant_ && (value.source_.edition_.variant_ != pending->exactVariant_ ||
                                                value.source_.edition_.extent_ != domain::MediaExtent::FullTrack)) ||
                    (pending->verified_ && value.source_ != pending->verified_->source_) ||
                    (pending->mode_ == SwitchStartMode::FromCurrentPosition &&
                     (!value.source_.seekable_ || !value.timelineAligned_ ||
                      !whole_timeline(value.source_, value.legacyWholeAssetsVerified_) || !recovery_.timeline_ ||
                      recovery_.timeline_->legacyHint_ ||
                      !whole_timeline(recovery_.timeline_->source_, value.legacyWholeAssetsVerified_))))
                {
                    return fail_source(domain::ErrorCode::ResolveFailed, "player.source_switch_unverified",
                                       pending->target_);
                }
                if (pending->verified_)
                {
                    return snapshot_; /* Do not overwrite accepted evidence on redelivery. */
                }
                const auto permit = try_player_id<SourceSwitchPermit>();
                if (!permit)
                    return id_failure(snapshot_);
                pending->verified_ = VerifiedSourceSwitch{value.source_, *permit, now};
                bufferingObserved_ = true; /* Preparation authorizes this candidate's buffering phase. */
                if (snapshot_.state_ == PlaybackState::Switching)
                {
                    snapshot_.state_ = PlaybackState::Buffering;
                }
            }
            else if constexpr (std::same_as<Event, BufferingStarted>)
            {
                if (snapshot_.pendingSourceSwitch_ && !snapshot_.pendingSourceSwitch_->verified_)
                {
                    return snapshot_; /* Buffer availability alone does not verify a candidate. */
                }
                if (bufferingObserved_)
                {
                    return snapshot_;
                }
                if (!is_preparing(snapshot_.state_) && !pausedBeforeAnchor)
                {
                    return invalid_state(snapshot_, "player.buffering_started_invalid_state");
                }
                bufferingObserved_ = true;
                if (can_publish_pending_start())
                {
                    return publish_start();
                }
                if (snapshot_.state_ == PlaybackState::Buffering || pausedBeforeAnchor)
                {
                    return snapshot_;
                }
                snapshot_.state_ = PlaybackState::Buffering;
            }
            else if constexpr (std::same_as<Event, OutputControlReady>)
            {
                if (snapshot_.pipelineRetained_)
                {
                    return snapshot_;
                }
                snapshot_.pipelineRetained_ = true;
                if (snapshot_.intent_ == PlaybackIntent::Pause)
                {
                    request_output_pause(); /* Readiness, not a phase name, makes a physical ACK possible. */
                }
            }
            else if constexpr (std::same_as<Event, PlaybackStarted>)
            {
                return accept_start(value, now);
            }
            else if constexpr (std::same_as<Event, PlaybackClockUpdated>)
            {
                const auto& sample = value.clock_;
                const auto* start  = known_start();
                if (!start || !valid_output_clock(sample, snapshot_, now) ||
                    !matches_window_rate(sample, start->previewWindow_) || sample.sampledAt_ <= lastClockSampleAt_)
                {
                    return snapshot_;
                }
                if (auto failed = reject_preview_overrun(sample))
                    return std::move(*failed);
                /* Update the output's navigation checkpoint even if its public phase is delayed. */
                lastClockSampleAt_        = sample.sampledAt_;
                confirmedPositionFloorMs_ = std::max(confirmedPositionFloorMs_, sample.confirmedPositionMs_);
                const auto oldDuration    = snapshot_.durationMs_;
                const bool audible    = snapshot_.intent_ == PlaybackIntent::Play && !snapshot_.pendingPauseRequest_ &&
                                        sample.sampledAt_ > displayAfter_ &&
                                        (has_clock_anchor() || can_publish_pending_start());
                const auto position   = observed_position(audible ? sample.positionMs_ : confirmedPositionFloorMs_);
                recovery_.positionMs_ = std::max(recovery_.positionMs_, position);
                if (audible && snapshot_.state_ == PlaybackState::Playing &&
                    recovery_.positionMs_ > snapshot_.positionMs_)
                {
                    snapshot_.positionMs_ = recovery_.positionMs_;
                }
                else if (oldDuration == snapshot_.durationMs_)
                {
                    return snapshot_;
                }
            }
            else if constexpr (std::same_as<Event, PlaybackPaused>)
            {
                return accept_pause(value, now);
            }
            else if constexpr (std::same_as<Event, PlaybackStopped>)
            {
                if (!is_active_state(snapshot_.state_))
                {
                    return invalid_state(snapshot_, "player.playback_stopped_invalid_state");
                }
                if (value.naturalTail_ && snapshot_.intent_ == PlaybackIntent::Play)
                    settle_natural_end();
                else
                    stop_playback();
            }
            else if constexpr (std::same_as<Event, PlaybackEnded>)
            {
                return accept_end(value.drain_, now);
            }
            else if constexpr (std::same_as<Event, PlaybackFailed>)
            {
                if (!is_active_state(snapshot_.state_))
                {
                    return invalid_state(snapshot_, "player.playback_failed_invalid_state");
                }
                return accept_failure(value.failure_, now);
            }
            commit_change();
            return snapshot_;
        },
        event);
}

PlayerResult PlayerService::accept_resolution(const PlaybackSource& source)
{
    if (snapshot_.pendingSourceSwitch_ || known_start())
        return invalid_argument(snapshot_, "player.unexpected_resolved_source");
    const bool restoring = awaiting_restore_resolution();
    if (!accepts_resolution(source) ||
        (restoring && (source.id_ != restoreCheckpoint_->source_ || source.edition_ != restoreCheckpoint_->edition_)))
    {
        if (restoring)
            return fail_source(domain::ErrorCode::ResolveFailed, "player.restore_media_mismatch", source.id_);
        return invalid_argument(snapshot_, "player.unexpected_resolved_source");
    }
    if ((restoring || pendingSeek_) && !source.seekable_)
        return fail_source(domain::ErrorCode::Unsupported, "player.seek_unsupported", source.id_);

    const auto previousDuration = snapshot_.durationMs_;
    if (restoring)
    {
        /* This is a saved offset on the verified timeline, not a slider request bounded by catalog duration. */
        const auto request = try_player_id<RestoreRequestId>();
        if (!request)
            return id_failure(snapshot_);
        restoreRequest_ = *request;
        recovery_       = {restoreCheckpoint_->positionMs_, SeekTimeline{source}};
        if (!pendingSeek_)
            pendingSeek_ = recovery_;
        if (snapshot_.state_ == PlaybackState::Resolving)
            snapshot_.state_ = PlaybackState::Seeking;
    }
    resolvedThisAttempt_ = source;
    if (pendingSeek_)
        pendingSeek_->timeline_ = SeekTimeline{source};
    if (recovery_.timeline_ && recovery_.timeline_->legacyHint_ && recovery_.timeline_->accepts(source))
        recovery_.timeline_ = SeekTimeline{source};
    restore_uncommitted_duration();
    if (restoring || snapshot_.durationMs_ != previousDuration || snapshot_.canSeek_ != seek_available())
        commit_change();
    return snapshot_;
}

bool PlayerService::can_publish_pending_start() const noexcept
{
    if (!pendingOutputStart_)
    {
        return false;
    }
    const auto& [start, receivedInBudget] = *pendingOutputStart_;
    /* A late first delivery needs a newer same-generation resume to grant Play. */
    return snapshot_.intent_ == PlaybackIntent::Pause || receivedInBudget ||
           (lastResumeAt_ && start.startedAt_ <= *lastResumeAt_ &&
            start.observedResume_.value() < snapshot_.resumeEpoch_.value());
}

PlayerResult PlayerService::accept_start(const PlaybackStarted& start, domain::SteadyTimePoint now)
{
    if (const auto* known = known_start())
    {
        if (!same_start(start, *known))
        {
            return invalid_argument(snapshot_, "player.conflicting_output_start");
        }
        return snapshot_; /* Same physical start, not a second control or publication. */
    }
    if (auto rejected = validate_start(start, now))
    {
        return std::move(*rejected);
    }
    const auto oldDuration = snapshot_.durationMs_;
    record_start(start, now);
    if (bufferingObserved_ && can_publish_pending_start())
    {
        return publish_start();
    }
    if (auto ended = settle_pending_drain())
    {
        return std::move(*ended); /* Start and EOF suffice for terminal settlement, not for entering Playing. */
    }
    if (snapshot_.intent_ == PlaybackIntent::Pause && !snapshot_.pipelineRetained_)
    {
        /* The producer's expired budget cannot suppress a new pause against physically running output. */
        request_output_pause();
        commit_change();
    }
    else if (snapshot_.durationMs_ != oldDuration || snapshot_.canSeek_ != seek_available())
    {
        commit_change();
    }
    return snapshot_;
}

std::optional<PlayerResult> PlayerService::validate_start(const PlaybackStarted& start, domain::SteadyTimePoint now)
{
    if (awaiting_restore_resolution())
        return invalid_state(snapshot_, "player.restore_not_resolved");
    if (start.source_ &&
        (!valid_edition(*start.source_) ||
         (start.source_->edition_.previewEndMs_ && start.startPositionMs_ > *start.source_->edition_.previewEndMs_)))
        return invalid_argument(snapshot_, "player.invalid_preview_range");
    const auto  end    = start.source_ ? start.source_->edition_.previewEndMs_ : std::nullopt;
    const auto& window = start.previewWindow_;
    if (window.has_value() != end.has_value() ||
        (window &&
         (window->end_ms() != *end || window->start_position_ms() != start.startPositionMs_ || !window->frame_count())))
        return invalid_argument(snapshot_, "player.invalid_preview_window");
    if (start.startedAt_ > now)
    {
        return invalid_argument(snapshot_, "player.playback_started_in_future");
    }
    if (start.observedResume_.value() > snapshot_.resumeEpoch_.value())
    {
        return invalid_argument(snapshot_, "player.unissued_resume_epoch");
    }
    if (const auto& pending = snapshot_.pendingSourceSwitch_)
    {
        if (!pending->verified_)
        {
            return invalid_state(snapshot_, "player.source_switch_not_prepared");
        }
        const auto* permit = std::get_if<SourceSwitchPermit>(&start.evidence_);
        if (!permit || !authorized(*pending, *permit, start.startedAt_))
        {
            return invalid_state(snapshot_, "player.source_switch_not_authorized");
        }
        if (start.source_ != pending->verified_->source_ || start.startPositionMs_ != pending->targetPositionMs_)
        {
            return fail_source(domain::ErrorCode::ResolveFailed, "player.source_switch_start_mismatch",
                               pending->target_);
        }
    }
    else if (pendingSeek_)
    {
        const bool matches = start.source_ && accepts_resolution(*start.source_);
        if (matches && !start.source_->seekable_)
        {
            return fail_source(domain::ErrorCode::Unsupported, "player.seek_unsupported", start.source_->id_);
        }
        const auto* landing = std::get_if<SeekLanding>(&start.evidence_);
        if (landing && landing->restoreRequest_ != restoreRequest_)
            return invalid_state(snapshot_, "player.restore_request_mismatch");
        if (!landing || !matches || landing->targetPositionMs_ != pendingSeek_->positionMs_ ||
            start.startPositionMs_ < pendingSeek_->positionMs_)
        {
            return fail_source(domain::ErrorCode::DecodeFailed, "player.seek_unconfirmed", snapshot_.source_);
        }
    }
    else
    {
        if (!std::holds_alternative<std::monostate>(start.evidence_))
        {
            return invalid_state(snapshot_, "player.unexpected_start_evidence");
        }
        const auto& timeline = navigation_position().timeline_;
        const auto  legacy   = legacy_identity(item_->source_);
        if ((start.source_ && !accepts_resolution(*start.source_)) ||
            (!start.source_ && (resolvedThisAttempt_ || exactVariant_ || (item_->source_ && !legacy) ||
                                (timeline && (!legacy || !timeline->source_.same_media(*legacy))))))
        {
            return invalid_argument(snapshot_, "player.unexpected_start_source");
        }
    }

    return std::nullopt;
}

void PlayerService::record_start(const PlaybackStarted& start, domain::SteadyTimePoint receivedAt) noexcept
{
    pendingOutputStart_ = StagedStart{start, active_context(start.context_, receivedAt)};
    pendingSeek_.reset(); /* This seek landed; later steps are relative to the actual output. */
    lastClockSampleAt_        = start.startedAt_;
    confirmedPositionFloorMs_ = start.startPositionMs_;
    const auto source         = start.source_ ? start.source_ : legacy_identity(item_->source_);
    recovery_ = {observed_position(start.startPositionMs_), source.transform([](auto s) { return SeekTimeline{s}; })};
}

void PlayerService::install_pending_start() noexcept
{
    if (!pendingOutputStart_)
    {
        return;
    }
    outputAnchor_ = std::move(pendingOutputStart_->start_);
    pendingOutputStart_.reset();
    if (outputAnchor_->source_)
    {
        bind_source(*outputAnchor_->source_);
    }
    else if (const auto legacy = legacy_identity(item_->source_))
    {
        bind_source(*legacy);
    }
    discard_pending_navigation();
    snapshot_.atConfirmedEnd_ = false;
    recovery_.positionMs_     = observed_position(recovery_.positionMs_);
    snapshot_.positionMs_     = recovery_.positionMs_;
}

std::optional<PlayerResult> PlayerService::settle_pending_drain()
{
    const auto* start = known_start();
    if (!start || !pendingOutputDrain_)
    {
        return std::nullopt;
    }
    const auto drain = std::exchange(pendingOutputDrain_, std::nullopt);
    if ((drain->start_ && *drain->start_ != start->reference()) || !covers_current_output(drain->finalClock_))
    {
        return std::nullopt; /* An early drain cannot invalidate the real start. */
    }
    install_pending_start();
    return finish_output_drain(*drain);
}

PlayerResult PlayerService::publish_start()
{
    install_pending_start();
    if (auto settled = settle_pending_drain())
    {
        return std::move(*settled);
    }
    const bool firstOutput      = !snapshot_.pipelineRetained_;
    snapshot_.pipelineRetained_ = true;
    if (snapshot_.intent_ == PlaybackIntent::Play)
    {
        apply_play_intent();
    }
    else
    {
        snapshot_.state_ = PlaybackState::Paused;
        if (firstOutput)
        {
            request_output_pause();
        }
    }
    commit_change();
    return snapshot_;
}

std::optional<PlaybackSource> PlayerService::expected_source() const noexcept
{
    if (resolvedThisAttempt_)
        return resolvedThisAttempt_;
    return navigation_position().timeline_.transform([](const SeekTimeline& timeline) { return timeline.source_; });
}

bool PlayerService::SeekTimeline::accepts(const PlaybackSource& actual) const noexcept
{
    /* Only an ID-only single-asset seek may be enriched on reopen, and only to the same source's whole recording. */
    return source_.same_media(actual) ||
           (legacyHint_ && actual.id_ == source_.id_ && actual.edition_.extent_ == domain::MediaExtent::FullTrack);
}

bool PlayerService::accepts_resolution(const PlaybackSource& source) const noexcept
{
    const auto& timeline = navigation_position().timeline_;
    return playable_edition(source) && (!timeline || timeline->accepts(source)) &&
           (!requestedSource_ || source.id_ == *requestedSource_) &&
           (!exactVariant_ ||
            (source.edition_.variant_ == exactVariant_ && source.edition_.extent_ == domain::MediaExtent::FullTrack)) &&
           (!resolvedThisAttempt_ || source == *resolvedThisAttempt_);
}

void PlayerService::bind_source(PlaybackSource source) noexcept
{
    if (restoreCheckpoint_ || !item_->source_ || !item_->source_->same_media(source))
    {
        snapshot_.durationMs_       = duration_hint(*item_, source);
        snapshot_.durationMeasured_ = false;
    }
    if (const auto& switched = snapshot_.pendingSourceSwitch_)
    {
        requestedSource_ = switched->target_;
        exactVariant_    = switched->exactVariant_;
    }
    restoreRequest_.reset();
    restoreCheckpoint_.reset(); /* The physical start or frameless EOF has replaced the imported checkpoint. */
    recovery_.timeline_      = SeekTimeline{source};
    snapshot_.activeBinding_ = source;
    item_->source_           = source;
    snapshot_.source_        = source.id_;
}

void PlayerService::discard_short_duration_hint(std::uint32_t positionMs) noexcept
{
    if (!(item_->source_ && item_->source_->edition_.extent_ == domain::MediaExtent::Preview) &&
        !snapshot_.durationMeasured_ && snapshot_.durationMs_ && positionMs > *snapshot_.durationMs_)
    {
        snapshot_.durationMs_.reset();
    }
}

std::uint32_t PlayerService::observed_position(std::uint32_t positionMs) noexcept
{
    if (const auto* start = known_start(); start && start->source_)
    {
        positionMs = clamp_to_duration(positionMs, start->source_->edition_.previewEndMs_);
    }
    if (pendingOutputStart_ && pendingOutputStart_->start_.source_ &&
        (!item_->source_ || !pendingOutputStart_->start_.source_->same_media(*item_->source_)))
    {
        return positionMs; /* Do not apply a staged source's evidence to the previous binding's duration. */
    }
    discard_short_duration_hint(positionMs);
    return clamp_to_duration(positionMs, snapshot_.durationMs_);
}

} /* namespace tone_ferry::core::application */
