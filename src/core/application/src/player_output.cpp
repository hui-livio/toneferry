module ToneFerry.Core.Application;

import :PlayerTransitions;
import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::application
{
using namespace player_detail;

PlayerResult PlayerService::accept_end(const PlaybackDrain& drain, domain::SteadyTimePoint now)
{
    if (awaiting_restore_resolution())
        return invalid_state(snapshot_, "player.restore_not_resolved");
    if (const auto* output = std::get_if<DrainedOutput>(&drain))
    {
        return accept_output_drain(*output, now);
    }
    const auto& landing = std::get<DrainedSeekEnd>(drain);
    if (landing.restoreRequest_ != restoreRequest_)
        return invalid_state(snapshot_, "player.restore_request_mismatch");
    if (known_start())
    {
        return invalid_state(snapshot_, "player.unexpected_seek_end");
    }
    const auto& pending = snapshot_.pendingSourceSwitch_;
    if (const auto& confirmation = landing.switchConfirmation_)
    {
        if (confirmation->confirmedAt_ > now)
        {
            return invalid_argument(snapshot_, "player.switch_end_in_future");
        }
        if (!pending || !authorized(*pending, confirmation->permit_, confirmation->confirmedAt_))
        {
            return invalid_state(snapshot_, "player.source_switch_not_authorized");
        }
    }
    else if (pending)
    {
        return invalid_state(snapshot_, "player.source_switch_not_authorized");
    }
    const auto target   = pending ? pending->targetPositionMs_ : navigation_position().positionMs_;
    auto       expected = pending ? std::optional{pending->verified_->source_} : expected_source();
    /* An ID-only, unlocked legacy seek may land without a first frame. Its hint cannot supply the quality. */
    if (!expected && !exactVariant_)
        expected = legacy_identity(item_->source_);
    const auto source = expected ? std::optional{expected->id_} : requestedSource_;
    if (!expected || landing.edition_ != expected->edition_ || landing.source_ != expected->id_ ||
        landing.targetPositionMs_ != target || landing.endPositionMs_ != target ||
        (pending && pending->mode_ != SwitchStartMode::FromCurrentPosition))
    {
        return pending ? fail_source(domain::ErrorCode::ResolveFailed, "player.source_switch_end_mismatch", source)
                       : fail_source(domain::ErrorCode::DecodeFailed, "player.seek_end_unconfirmed", source);
    }
    return finish_drain(landing.endPositionMs_, expected);
}

PlayerResult PlayerService::accept_output_drain(const DrainedOutput& output, domain::SteadyTimePoint now)
{
    const auto& ref   = output.start_;
    const auto& clock = output.finalClock_;
    if (!valid_output_clock(clock, snapshot_, now) || (ref && !matches_window_rate(clock, ref->previewWindow_)))
    {
        return invalid_argument(snapshot_, "player.invalid_drain_clock");
    }
    if (ref && ref->startedAt_ > now)
    {
        return invalid_argument(snapshot_, "player.drain_start_in_future");
    }
    if (ref && ref->observedResume_.value() > snapshot_.resumeEpoch_.value())
    {
        return invalid_argument(snapshot_, "player.unissued_resume_epoch");
    }
    if (ref && clock.sampledAt_ < ref->startedAt_)
    {
        return invalid_argument(snapshot_, "player.drain_clock_before_start");
    }
    if (const auto* start = known_start())
    {
        if (ref && *ref != start->reference())
        {
            return invalid_argument(snapshot_, "player.drain_start_mismatch");
        }
        if (!covers_current_output(clock))
        {
            return invalid_argument(snapshot_, "player.stale_drain_clock");
        }
        install_pending_start();
        return finish_output_drain(output);
    }

    /* Only one start can anchor a generation. Navigation additionally requires evidence captured at that output. */
    if (const auto& pending = snapshot_.pendingSourceSwitch_)
    {
        const auto* permit = ref ? std::get_if<SourceSwitchPermit>(&ref->evidence_) : nullptr;
        if (!permit || !authorized(*pending, *permit, ref->startedAt_))
        {
            return invalid_state(snapshot_, "player.source_switch_not_authorized");
        }
    }
    else if (pendingSeek_)
    {
        const auto* seek = ref ? std::get_if<SeekLanding>(&ref->evidence_) : nullptr;
        if (!seek || seek->restoreRequest_ != restoreRequest_ || seek->targetPositionMs_ != pendingSeek_->positionMs_)
        {
            return invalid_state(snapshot_, "player.unconfirmed_seek_drain");
        }
    }
    else if (ref && !std::holds_alternative<std::monostate>(ref->evidence_))
    {
        return invalid_state(snapshot_, "player.unexpected_start_evidence");
    }
    if (pendingOutputDrain_ && *pendingOutputDrain_ != output)
    {
        return invalid_argument(snapshot_, "player.conflicting_output_drain");
    }
    pendingOutputDrain_ = output;
    return snapshot_; /* No public change or consumed ACK until PlaybackStarted itself validates. */
}

PlayerResult PlayerService::finish_output_drain(const DrainedOutput& output)
{
    if (auto rejected = apply_final_clock(output.finalClock_, output.finalClock_.positionMs_))
    {
        return std::move(*rejected);
    }
    return finish_drain(output.endPositionMs_);
}

bool PlayerService::covers_current_output(const audio::AudioClockSnapshot& clock) const noexcept
{
    const auto* start = known_start();
    return start && matches_window_rate(clock, start->previewWindow_) &&
           covers_checkpoint(clock, lastClockSampleAt_, confirmedPositionFloorMs_) &&
           clock.positionMs_ >= recovery_.positionMs_;
}

std::optional<PlayerResult> PlayerService::reject_preview_overrun(const audio::AudioClockSnapshot& clock)
{
    const auto* start = known_start();
    if (!start || !start->previewWindow_)
        return std::nullopt;
    const auto window = *start->previewWindow_; /* Installing the staged start invalidates the old anchor. */
    if (clock.confirmedPositionMs_ <= window.end_ms() && clock.confirmed_frame_count() <= window.frame_count())
        return std::nullopt;
    install_pending_start(); /* Attribute the terminal checkpoint to the actual, possibly staged, output. */
    recovery_.positionMs_ = clamp_to_duration(window.end_ms(), snapshot_.durationMs_);
    return fail_source(domain::ErrorCode::DecodeFailed, "player.preview_limit_exceeded", snapshot_.source_);
}

std::optional<PlayerResult> PlayerService::apply_final_clock(const audio::AudioClockSnapshot& clock,
                                                             std::uint32_t                    navigationMs)
{
    if (auto failed = reject_preview_overrun(clock))
        return failed;
    if (snapshot_.durationMeasured_ && clock.confirmedPositionMs_ > *snapshot_.durationMs_)
    {
        /* Use the same measured bound as a periodic sample, even if the terminal event arrived first. Not EOF. */
        recovery_.positionMs_ = *snapshot_.durationMs_;
        return fail_source(domain::ErrorCode::DecodeFailed, "player.conflicting_source_end", snapshot_.source_);
    }
    lastClockSampleAt_        = clock.sampledAt_;
    confirmedPositionFloorMs_ = clock.confirmedPositionMs_;
    /* The monotonic display can disprove a catalog hint even when the restart uses a lower exact frame count. */
    discard_short_duration_hint(clock.positionMs_);
    recovery_.positionMs_ = clamp_to_duration(navigationMs, snapshot_.durationMs_);
    return std::nullopt;
}

PlayerResult PlayerService::finish_drain(std::optional<std::uint32_t>  measuredEnd,
                                         std::optional<PlaybackSource> candidate)
{
    const auto  source = candidate ? std::optional{candidate->id_} : snapshot_.source_;
    const auto& actual = candidate ? candidate : item_->source_;
    if (measuredEnd && actual && actual->edition_.previewEndMs_ && *measuredEnd > *actual->edition_.previewEndMs_)
        return fail_source(domain::ErrorCode::DecodeFailed, "player.invalid_preview_range", source);
    if (snapshot_.durationMeasured_ && (!candidate || (item_->source_ && candidate->same_media(*item_->source_))) &&
        measuredEnd && measuredEnd != snapshot_.durationMs_)
    {
        return fail_source(candidate ? domain::ErrorCode::ResolveFailed : domain::ErrorCode::DecodeFailed,
                           "player.conflicting_source_end", source);
    }
    if (candidate)
    {
        bind_source(*candidate); /* A different candidate is not subject to the previous source's measured end. */
        snapshot_.pendingSourceSwitch_.reset();
    }
    /* A measured drain can correct latency-based projections, but not contradict a confirmed frame. */
    if (has_clock_anchor() && measuredEnd && *measuredEnd < confirmedPositionFloorMs_)
    {
        measuredEnd.reset();
    }
    if (measuredEnd)
    {
        if (snapshot_.source_)
        {
            snapshot_.durationMs_       = measuredEnd;
            snapshot_.durationMeasured_ = true;
        }
        else if (snapshot_.durationMs_ != measuredEnd)
        {
            /* Use this output's final position, but do not cache a source duration without a source ID. */
            snapshot_.durationMs_.reset();
        }
    }
    /* Compute before freeing the clock. A frozen display can lag real frames; neither is a duration measurement. */
    const auto savedEnd =
        measuredEnd.value_or(snapshot_.durationMeasured_ ? *snapshot_.durationMs_ : recovery_.positionMs_);
    if (snapshot_.intent_ == PlaybackIntent::Pause)
    {
        release_pipeline();
        discard_pending_navigation();
        snapshot_.state_ = PlaybackState::Paused;
        /* An EOF without a measured timestamp is still terminal; do not promote a catalog hint to an actual landing. */
        snapshot_.positionMs_     = savedEnd;
        recovery_.positionMs_     = savedEnd;
        snapshot_.atConfirmedEnd_ = true;
    }
    else
    {
        settle_natural_end();
    }
    commit_change();
    return snapshot_;
}

void PlayerService::apply_play_intent() noexcept
{
    /* An anchor and a reusable output are independent prerequisites. Keep other preparation phases intact. */
    if (has_clock_anchor())
    {
        snapshot_.state_ = snapshot_.pendingPauseRequest_ ? PlaybackState::Buffering : PlaybackState::Playing;
        if (snapshot_.state_ == PlaybackState::Playing)
        {
            snapshot_.positionMs_ = recovery_.positionMs_;
        }
    }
    else if (snapshot_.state_ == PlaybackState::Paused)
    {
        snapshot_.state_ = PlaybackState::Buffering;
    }
}

PlayerResult PlayerService::resume_current_attempt()
{
    /* Read before mutation; a queued pre-resume estimate must not move the display after resume. */
    const auto resumedAt     = clock_();
    lastResumeAt_            = resumedAt;
    snapshot_.resumeEpoch_   = ResumeEpoch{snapshot_.resumeEpoch_.value() + 1};
    displayAfter_            = std::max(displayAfter_, resumedAt);
    snapshot_.intent_        = PlaybackIntent::Play;
    snapshot_.userInitiated_ = true;
    if (bufferingObserved_ && pendingOutputStart_)
    {
        return publish_start(); /* The validated physical start already predates this new command. */
    }
    apply_play_intent();
    commit_change();
    return snapshot_;
}

PlayerResult PlayerService::accept_pause(const PlaybackPaused& pause, domain::SteadyTimePoint now)
{
    if (!is_active_state(snapshot_.state_))
    {
        return invalid_state(snapshot_, "player.playback_paused_invalid_state");
    }
    if (pause.request_ && pause.request_ != snapshot_.pendingPauseRequest_)
    {
        return snapshot_; /* A receipt cannot act on behalf of another request. */
    }
    const auto& [output, interruption] = pause.result_;
    if (!pause.request_ && !interruption)
    {
        return invalid_argument(snapshot_, "player.pause_result_without_cause");
    }
    if (interruption && interruption->observedResume_.value() > snapshot_.resumeEpoch_.value())
    {
        return invalid_argument(snapshot_, "player.unissued_resume_epoch");
    }
    const bool fresh = interruption && (!lastDeviceInterruption_ || interruption->sequence_ > *lastDeviceInterruption_);
    if (!pause.request_ && !fresh)
    {
        return snapshot_;
    }
    /* A previously observed device notification cannot change intent again. A matching receipt must
     * still complete its own control, even when it carries that same observation. */
    const bool interrupted = fresh && interruption->observedResume_ == snapshot_.resumeEpoch_;
    if (const auto* drain = std::get_if<PlaybackDrain>(&output))
    {
        return accept_end(*drain, now); /* Terminal facts take precedence over either pause cause. */
    }
    if (const auto* failure = std::get_if<PlaybackFailure>(&output))
    {
        return accept_failure(*failure, now);
    }
    if (const auto* release = std::get_if<ReleasedOutput>(&output))
    {
        return accept_release(*release, interrupted, now);
    }

    /* Retained output. Record even an old-epoch interruption for deduplication, not for changing intent. */
    if (fresh)
    {
        lastDeviceInterruption_ = interruption->sequence_;
    }
    if (!pause.request_ && (!interrupted || (snapshot_.state_ == PlaybackState::Paused && snapshot_.pipelineRetained_)))
    {
        return snapshot_;
    }
    if (pause.request_)
    {
        snapshot_.pendingPauseRequest_.reset();
    }
    if (interrupted)
    {
        snapshot_.intent_ = PlaybackIntent::Pause;
    }
    snapshot_.pipelineRetained_ = true;
    if (bufferingObserved_ && !snapshot_.pendingPauseRequest_ && can_publish_pending_start())
    {
        install_pending_start(); /* Retention alone does not grant Play to expired work. */
    }
    if (snapshot_.intent_ == PlaybackIntent::Play)
    {
        displayAfter_ = std::max(displayAfter_, now);
        apply_play_intent();
    }
    else
    {
        snapshot_.state_ = PlaybackState::Paused;
    }
    commit_change();
    return snapshot_;
}

std::optional<PlayerResult> PlayerService::reconcile_teardown(const std::optional<OutputCheckpoint>& checkpoint,
                                                              domain::SteadyTimePoint                now)
{
    const auto* known = known_start();
    if (!checkpoint)
    {
        if (known)
        {
            return invalid_argument(snapshot_, "player.missing_teardown_checkpoint");
        }
        return std::nullopt; /* The output was released or failed before it started. */
    }
    const auto& [start, clock] = *checkpoint;
    if (!matches_attempt(snapshot_, start.context_))
    {
        return invalid_argument(snapshot_, "player.teardown_start_context_mismatch");
    }
    if (known && !same_start(start, *known))
    {
        return invalid_argument(snapshot_, "player.teardown_start_mismatch");
    }
    if (!valid_output_clock(clock, snapshot_, now) || !matches_window_rate(clock, start.previewWindow_) ||
        !covers_checkpoint(clock, start.startedAt_, start.startPositionMs_) || (known && !covers_current_output(clock)))
    {
        return invalid_argument(snapshot_, "player.invalid_teardown_clock");
    }
    if (!known)
    {
        if (auto rejected = validate_start(start, now))
        {
            return rejected;
        }
        record_start(start, now);
    }
    install_pending_start();
    if (auto rejected = apply_final_clock(clock, clock.restart_position_ms()))
    {
        return rejected;
    }
    return settle_pending_drain();
}

PlayerResult PlayerService::accept_release(const ReleasedOutput& release, bool interrupted, domain::SteadyTimePoint now)
{
    if (auto settled = reconcile_teardown(release.checkpoint_, now))
    {
        return std::move(*settled);
    }
    if (interrupted)
    {
        snapshot_.intent_ = PlaybackIntent::Pause;
        discard_pending_navigation(); /* Cancel only what had not actually started before the device was lost. */
    }
    release_pipeline();
    if (snapshot_.intent_ == PlaybackIntent::Play)
    {
        /* en: The output is already released. A failed restart must settle as Failed.
         * zh_CN: 输出已经释放，无法重新开始时必须进入失败态。 */
        const auto ids = prepare_attempt();
        if (!ids)
            return fail_source(domain::ErrorCode::Internal, "player.id_unavailable", std::nullopt);
        begin_attempt(*ids);
    }
    else
    {
        snapshot_.state_      = PlaybackState::Paused;
        snapshot_.positionMs_ = navigation_position().positionMs_;
    }
    commit_change();
    return snapshot_;
}

PlayerResult PlayerService::accept_failure(const PlaybackFailure& failure, domain::SteadyTimePoint now)
{
    if (auto settled = reconcile_teardown(failure.checkpoint_, now))
    {
        return std::move(*settled);
    }
    return fail_playback(failure.error_, failure.sourceSeekable_);
}

PlayerResult PlayerService::fail_playback(domain::ServiceError error, std::optional<bool> sourceSeekable)
{
    if (error.source_ && !snapshot_.pendingSourceSwitch_)
    {
        if (!sourceSeekable && pendingSeek_ && error.code_ == domain::ErrorCode::Unsupported)
            sourceSeekable = false;
        if (sourceSeekable)
        {
            if (item_->source_ && item_->source_->id_ == error.source_)
                item_->source_->seekable_ = *sourceSeekable;
            if (recovery_.timeline_ && recovery_.timeline_->source_.id_ == error.source_)
                recovery_.timeline_->source_.seekable_ = *sourceSeekable;
        }
    }
    snapshot_.positionMs_       = recovery_.positionMs_;
    snapshot_.state_            = PlaybackState::Failed;
    snapshot_.error_            = std::move(error);
    snapshot_.pipelineRetained_ = false;
    operationCancellation_.cancel();
    operationDeadline_ = domain::SteadyTimePoint::max();
    reset_attempt_observations();
    discard_pending_navigation();
    snapshot_.pendingPauseRequest_.reset();
    commit_change();
    return snapshot_;
}

PlayerResult PlayerService::fail_source(domain::ErrorCode code, const char* messageKey,
                                        std::optional<domain::SourceId> source)
{
    return fail_playback({.code_        = code,
                          .messageKey_  = messageKey,
                          .source_      = source,
                          .operation_   = snapshot_.operation_,
                          .safeDetails_ = {}});
}

std::optional<PlayerService::SeekTimeline> PlayerService::seek_origin() const noexcept
{
    if (pendingOutputStart_ && pendingOutputStart_->start_.source_)
        return SeekTimeline{*pendingOutputStart_->start_.source_};
    if (resolvedThisAttempt_)
        return SeekTimeline{*resolvedThisAttempt_};
    if (navigation_position().timeline_)
        return navigation_position().timeline_;
    if (!exactVariant_ && item_)
    {
        if (auto identity = legacy_identity(item_->source_))
            return SeekTimeline{*identity, true};
    }
    return std::nullopt;
}

bool PlayerService::seek_available() const noexcept
{
    const bool seekAllowed = snapshot_.state_ == PlaybackState::Buffering ||
                             snapshot_.state_ == PlaybackState::Playing || snapshot_.state_ == PlaybackState::Paused ||
                             snapshot_.state_ == PlaybackState::Seeking;
    if (!seekAllowed || !item_ || snapshot_.pendingSourceSwitch_ || awaiting_restore_resolution())
        return false;
    const auto origin = seek_origin();
    if (!origin || !origin->source_.seekable_)
        return false;
    /* Until a replacement is committed the displayed time is on the old media. */
    if (snapshot_.activeBinding_ && !origin->source_.same_media(*snapshot_.activeBinding_))
        return false;
    return origin->source_.edition_.extent_ != domain::MediaExtent::Preview || origin->source_.edition_.previewEndMs_ ||
           snapshot_.durationMeasured_;
}

void PlayerService::refresh_capabilities() noexcept
{
    snapshot_.canGoNext_     = navigation_target().has_value();
    snapshot_.canGoPrevious_ = snapshot_.currentItem_.has_value();
    snapshot_.canPlay_       = snapshot_.state_ != PlaybackState::Ended && (item_ || snapshot_.canGoNext_);
    snapshot_.canSeek_       = seek_available();
}

PlaybackEventContext PlayerService::event_context() const
{
    return PlaybackEventContext{
        .operation_  = snapshot_.operation_,
        .session_    = snapshot_.session_ ? *snapshot_.session_ : domain::PlaybackSessionId{domain::Uuid::random_v4()},
        .generation_ = snapshot_.generation_,
        .cancellation_ = operationCancellation_.observe(),
        .deadline_     = operationDeadline_,
    };
}

void PlayerService::release_pipeline() noexcept
{
    operationCancellation_.cancel();
    operationDeadline_ = domain::SteadyTimePoint::max();
    snapshot_.operation_.reset();
    snapshot_.session_.reset();
    snapshot_.pendingPauseRequest_.reset();
    reset_attempt_observations();
    if (snapshot_.pendingSourceSwitch_)
    {
        snapshot_.pendingSourceSwitch_->verified_.reset(); /* Never reuse a permit for a released pipeline. */
    }
    snapshot_.pipelineRetained_ = false;
    snapshot_.bufferedMs_       = 0;
}

void PlayerService::stop_playback() noexcept
{
    release_pipeline();
    const bool hadTimeline = recovery_.timeline_.has_value() || restoreCheckpoint_.has_value();
    restoreCheckpoint_.reset();
    recovery_ = {};
    discard_pending_navigation();
    if (hadTimeline)
        restore_uncommitted_duration();
    snapshot_.atConfirmedEnd_ = false;
    ++snapshot_.generation_;
    snapshot_.state_      = PlaybackState::Stopped;
    snapshot_.intent_     = PlaybackIntent::Pause;
    snapshot_.positionMs_ = 0;
}

void PlayerService::discard_pending_navigation() noexcept
{
    snapshot_.pendingSourceSwitch_.reset();
    if (pendingSeek_)
    {
        pendingSeek_.reset();
        restore_uncommitted_duration();
    }
}

void PlayerService::restore_uncommitted_duration() noexcept
{
    if (snapshot_.activeBinding_)
        return;
    if (restoreCheckpoint_)
    {
        const auto& saved = *restoreCheckpoint_;
        snapshot_.durationMs_ =
            saved.edition_.extent_ == domain::MediaExtent::Preview ? saved.edition_.previewEndMs_ : item_->durationMs_;
        if (snapshot_.durationMs_ && saved.positionMs_ > *snapshot_.durationMs_)
            snapshot_.durationMs_.reset();
        return;
    }
    const auto expected   = expected_source();
    snapshot_.durationMs_ = duration_hint(*item_, expected ? expected : item_->source_);
}

void PlayerService::reset_attempt_observations() noexcept
{
    restoreRequest_.reset();
    if (resolvedThisAttempt_ || navigation_position().timeline_)
    {
        resolvedThisAttempt_.reset();
        restore_uncommitted_duration();
    }
    bufferingObserved_ = false;
    lastResumeAt_.reset();
    pendingOutputStart_.reset();
    outputAnchor_.reset();
    pendingOutputDrain_.reset();
    snapshot_.resumeEpoch_ = ResumeEpoch{0};
    lastDeviceInterruption_.reset();
    confirmedPositionFloorMs_ = 0;
    lastClockSampleAt_        = domain::SteadyTimePoint::min();
    displayAfter_             = domain::SteadyTimePoint::min();
}

void PlayerService::commit_change() noexcept
{
    refresh_capabilities();
    ++snapshot_.revision_;
}

} /* namespace tone_ferry::core::application */
