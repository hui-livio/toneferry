module ToneFerry.Core.Application;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::application
{
namespace
{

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

} /* namespace */

std::optional<SavedPlaybackPosition> PlayerService::saved_position() const noexcept
{
    if (restoreCheckpoint_ && !known_start())
        return restoreCheckpoint_;
    if (!item_ || !recovery_.timeline_ || recovery_.timeline_->legacyHint_)
        return std::nullopt;
    const auto& media = recovery_.timeline_->source_;
    if (!persistable_position(media.edition_, recovery_.positionMs_))
        return std::nullopt;
    return SavedPlaybackPosition{item_->queueItem_, item_->track_, media.id_, media.edition_, recovery_.positionMs_};
}

std::optional<RestoreSeekTarget> PlayerService::restore_seek_target(const PlaybackEventContext& context) const
{
    if (!restoreRequest_ || !pendingSeek_ || !matches_attempt(snapshot_, context) || !active_context(context, clock_()))
        return std::nullopt;
    return RestoreSeekTarget{*resolvedThisAttempt_, pendingSeek_->positionMs_, *restoreRequest_};
}

PlayerService::PlayerService(Clock clock) : clock_(std::move(clock))
{
    if (!clock_)
    {
        throw std::invalid_argument("PlayerService requires a monotonic clock");
    }
}

PlayerResult PlayerService::handle(const PlayerCommand& command)
{
    return std::visit(
        [this]<typename Command>(const Command& value) -> PlayerResult {
            if constexpr (std::same_as<Command, PlayCommand> || std::same_as<Command, ResumeCommand>)
            {
                if (!item_)
                {
                    if constexpr (std::same_as<Command, PlayCommand>)
                        if (const auto first{navigation_target()})
                            return select_queued_item(*first, true);
                    return invalid_state(snapshot_, "player.no_current_item");
                }
                if (is_preparing(snapshot_.state_) || (snapshot_.state_ == PlaybackState::Paused && snapshot_.session_))
                {
                    if (snapshot_.intent_ == PlaybackIntent::Play)
                    {
                        return snapshot_;
                    }
                    return resume_current_attempt();
                }
                if (snapshot_.state_ == PlaybackState::Playing)
                {
                    return snapshot_;
                }
                if (snapshot_.state_ != PlaybackState::Paused &&
                    !(std::same_as<Command, PlayCommand> &&
                      (snapshot_.state_ == PlaybackState::Failed || snapshot_.state_ == PlaybackState::Stopped)))
                {
                    return invalid_state(snapshot_, std::same_as<Command, PlayCommand> ? "player.play_invalid_state"
                                                                                       : "player.resume_invalid_state");
                }
                if (snapshot_.state_ == PlaybackState::Paused && snapshot_.atConfirmedEnd_ &&
                    !snapshot_.pendingSourceSwitch_)
                {
                    settle_natural_end();
                }
                else
                {
                    const bool freshSelection =
                        (snapshot_.state_ == PlaybackState::Stopped || snapshot_.state_ == PlaybackState::Failed) &&
                        recovery_.positionMs_ == 0;
                    if (freshSelection && recovery_.timeline_)
                    {
                        recovery_ = {};
                        restore_uncommitted_duration();
                    }
                    begin_attempt();
                    snapshot_.intent_ = PlaybackIntent::Play;
                }
                snapshot_.userInitiated_ = true;
                commit_change();
                return snapshot_;
            }
            else if constexpr (std::same_as<Command, LoadCommand>)
            {
                return load_item(value.item_,
                                 value.playImmediately_ ? PlaybackState::Resolving : PlaybackState::Stopped,
                                 value.exactVariant_);
            }
            else if constexpr (std::same_as<Command, RestoreItemCommand>)
            {
                if (snapshot_.state_ != PlaybackState::Idle)
                    return invalid_state(snapshot_, "player.restore_requires_idle");
                return load_item(value.item_, PlaybackState::Paused, std::nullopt, value.checkpoint_);
            }
            else if constexpr (std::same_as<Command, ReopenPausedCommand>)
            {
                if (snapshot_.state_ != PlaybackState::Paused || snapshot_.session_ || snapshot_.atConfirmedEnd_)
                    return invalid_state(snapshot_, "player.reopen_paused_seek_unavailable");
                if (!pendingSeek_)
                {
                    if (!recovery_.timeline_)
                        return invalid_state(snapshot_, "player.reopen_paused_seek_unavailable");
                    pendingSeek_ = recovery_;
                }
                begin_attempt();
                snapshot_.intent_        = PlaybackIntent::Pause;
                snapshot_.userInitiated_ = true;
                commit_change();
                return snapshot_;
            }
            else if constexpr (std::same_as<Command, NextCommand>)
            {
                const auto next{navigation_target()};
                return next ? select_queued_item(*next) : invalid_state(snapshot_, "player.no_next_item");
            }
            else if constexpr (std::same_as<Command, PreviousCommand>)
            {
                return navigate_previous();
            }
            else if constexpr (std::same_as<Command, RemoveQueueItemCommand>)
            {
                const auto found{std::ranges::find(
                    queue_, value.item_, [](const PlaybackQueueEntry& entry) { return entry.item_.queueItem_; })};
                if (found == queue_.end())
                    return invalid_argument(snapshot_, "player.queue_item_not_found");
                const auto target{current_after_remove(value.item_, snapshot_.currentItem_)};
                const bool removesCurrent{snapshot_.currentItem_ == value.item_};
                const auto successor{navigation_target()};
                const bool hasSuccessor{removesCurrent && successor && successor != value.item_};
                queue_.erase(found);
                if (!removesCurrent)
                {
                    commit_change();
                    return snapshot_;
                }
                if (target)
                {
                    /* en: Without a successor the last remaining row is selected for display, not replayed.
                     * zh_CN: 无后继时只选中最后一项供显示，不重播它。 */
                    if (!hasSuccessor)
                        stop_playback();
                    return select_queued_item(*target);
                }
                stop_playback();
                item_.reset();
                requestedSource_.reset();
                exactVariant_.reset();
                auto idle{PlaybackSnapshot::idle()};
                idle.revision_   = snapshot_.revision_;
                idle.generation_ = snapshot_.generation_;
                idle.volume_     = snapshot_.volume_;
                idle.muted_      = snapshot_.muted_;
                idle.repeat_     = snapshot_.repeat_;
                idle.shuffle_    = snapshot_.shuffle_;
                snapshot_        = std::move(idle);
                commit_change();
                return snapshot_;
            }
            else if constexpr (std::same_as<Command, PauseCommand>)
            {
                if (!item_)
                {
                    return invalid_state(snapshot_, "player.no_current_item");
                }
                if (!is_active_state(snapshot_.state_))
                {
                    return invalid_state(snapshot_, "player.pause_invalid_state");
                }
                if (snapshot_.intent_ == PlaybackIntent::Pause)
                {
                    return snapshot_;
                }
                if (has_clock_anchor())
                {
                    snapshot_.state_ = PlaybackState::Paused;
                }
                snapshot_.intent_ = PlaybackIntent::Pause;
                request_output_pause();
                snapshot_.userInitiated_ = true;
                commit_change();
                return snapshot_;
            }
            else if constexpr (std::same_as<Command, StopCommand>)
            {
                if (!item_)
                {
                    return invalid_state(snapshot_, "player.no_current_item");
                }
                stop_playback();
                snapshot_.userInitiated_ = true;
                commit_change();
                return snapshot_;
            }
            else if constexpr (std::same_as<Command, SeekCommand>)
            {
                if (value.expectedItem_ && value.expectedItem_ != snapshot_.currentItem_)
                {
                    return snapshot_;
                }
                return seek_to(value.positionMs_);
            }
            else if constexpr (std::same_as<Command, SeekByCommand>)
            {
                if (!snapshot_.canSeek_)
                {
                    return invalid_state(snapshot_, "player.seek_unavailable");
                }
                const bool atEnd = snapshot_.atConfirmedEnd_ && !pendingOutputStart_;
                if (value.offsetMs_ > 0 && atEnd)
                {
                    return snapshot_; /* EOF has no successor even when the terminal position was not measured. */
                }
                /* Bound the delta before adding, including INT64_MIN and INT64_MAX. */
                const std::int64_t base  = navigation_position().positionMs_;
                const std::int64_t end   = seek_duration().value_or(std::numeric_limits<std::uint32_t>::max());
                const auto         delta = std::clamp(value.offsetMs_, -base, end - base);
                /* At unmeasured EOF the last display may still be zero. Back means seek to the beginning. */
                if (delta == 0 && !(value.offsetMs_ < 0 && atEnd))
                {
                    return snapshot_;
                }
                return seek_to(static_cast<std::uint32_t>(base + delta));
            }
            else if constexpr (std::same_as<Command, SwitchSourceCommand>)
            {
                return switch_source(value);
            }
        },
        command);
}

PlayerResult PlayerService::load_item(const PlaybackItem& item, PlaybackState initialState,
                                      std::optional<domain::VariantId>     exactVariant,
                                      std::optional<SavedPlaybackPosition> checkpoint)
{
    if (item.source_ && !valid_edition(*item.source_))
        return invalid_argument(snapshot_, "player.invalid_preview_range");
    if (exactVariant &&
        (!item.source_ || (item.source_->edition_.variant_ && item.source_->edition_.variant_ != exactVariant) ||
         item.source_->edition_.extent_ == domain::MediaExtent::Preview))
        return invalid_argument(snapshot_, "player.load_variant_mismatch");
    if (item.durationMs_ && *item.durationMs_ == 0)
        return invalid_argument(snapshot_, "player.invalid_duration");
    if (checkpoint && !valid_checkpoint_for(*checkpoint, item))
        return invalid_argument(snapshot_, "player.invalid_restore_checkpoint");

    const bool playImmediately = initialState == PlaybackState::Resolving;
    operationCancellation_.cancel();
    item_ = item;
    snapshot_.activeBinding_.reset();
    snapshot_.source_  = item.source_ ? std::optional{item.source_->id_} : std::nullopt;
    restoreCheckpoint_ = checkpoint;
    recovery_          = {checkpoint ? checkpoint->positionMs_ : 0U, std::nullopt};
    requestedSource_   = snapshot_.source_;
    exactVariant_      = exactVariant;
    discard_pending_navigation();
    snapshot_.atConfirmedEnd_ = false;
    snapshot_.pendingPauseRequest_.reset();
    reset_attempt_observations();
    const bool invalidatesSession = snapshot_.session_.has_value() || snapshot_.state_ != PlaybackState::Idle;
    snapshot_.session_.reset();
    snapshot_.operation_.reset();
    if (invalidatesSession)
        ++snapshot_.generation_;
    snapshot_.currentItem_ = item.queueItem_;
    snapshot_.track_       = item.track_;
    restore_uncommitted_duration();
    snapshot_.durationMeasured_ = false;
    snapshot_.positionMs_       = recovery_.positionMs_;
    snapshot_.bufferedMs_       = 0;
    snapshot_.error_.reset();
    snapshot_.intent_        = playImmediately ? PlaybackIntent::Play : PlaybackIntent::Pause;
    snapshot_.state_         = initialState;
    snapshot_.userInitiated_ = playImmediately;
    if (playImmediately)
    {
        snapshot_.operation_ = domain::OperationId{domain::Uuid::random_v4()};
        snapshot_.session_   = domain::PlaybackSessionId{domain::Uuid::random_v4()};
        if (snapshot_.generation_ == 0)
            snapshot_.generation_ = 1;
    }
    snapshot_.pipelineRetained_ = false;
    operationCancellation_      = domain::CancellationToken{};
    operationDeadline_          = domain::SteadyTimePoint::max();
    commit_change();
    return snapshot_;
}

void PlayerService::set_queue(std::vector<PlaybackQueueEntry> entries, domain::PlaybackOptions options) noexcept
{
    for (std::size_t i{}; i < entries.size(); ++i)
        entries[i].listPosition_ = i;
    if (options.shuffle_)
        std::ranges::sort(entries, {}, &PlaybackQueueEntry::shuffleRank_);
    if (queue_ != entries || snapshot_.repeat_ != options.repeat_ || snapshot_.shuffle_ != options.shuffle_ ||
        snapshot_.volume_ != options.volume_ || snapshot_.muted_ != options.muted_)
    {
        snapshot_.volume_  = options.volume_;
        snapshot_.muted_   = options.muted_;
        snapshot_.repeat_  = options.repeat_;
        snapshot_.shuffle_ = options.shuffle_;
        queue_             = std::move(entries);
        commit_change();
    }
}

std::optional<domain::QueueItemId> PlayerService::navigation_target(bool previous) const noexcept
{
    constexpr std::uint32_t kRestartAfterMs{3000};
    const auto              id{[](const PlaybackQueueEntry& entry) { return entry.item_.queueItem_; }};
    const auto              available{[](const PlaybackQueueEntry& entry) { return !entry.unavailable_; }};
    const auto              current{std::ranges::find(queue_, snapshot_.currentItem_, id)};
    if (previous)
    {
        if (!item_ || navigation_position().positionMs_ > kRestartAfterMs || current == queue_.end())
            return snapshot_.currentItem_;
        const auto before{std::ranges::find_last_if(queue_.begin(), current, available)};
        if (before.empty() && snapshot_.repeat_ == domain::RepeatMode::All)
        {
            const auto last = std::ranges::find_last_if(queue_, available);
            if (!last.empty())
                return id(*last.begin());
        }
        return before.empty() ? snapshot_.currentItem_ : std::optional{id(*before.begin())};
    }
    const auto next{
        std::ranges::find_if(current == queue_.end() ? queue_.begin() : std::next(current), queue_.end(), available)};
    if (next == queue_.end() && current != queue_.end() && snapshot_.repeat_ == domain::RepeatMode::All)
    {
        const auto first = std::ranges::find_if(queue_, available);
        if (first != queue_.end())
            return id(*first);
    }
    return next == queue_.end() ? std::nullopt : std::optional{id(*next)};
}

std::optional<domain::QueueItemId>
PlayerService::current_after_remove(domain::QueueItemId item, std::optional<domain::QueueItemId> current) const noexcept
{
    if (current != item)
        return current;
    const auto id{[](const PlaybackQueueEntry& entry) { return entry.item_.queueItem_; }};
    const auto row{std::ranges::find(queue_, item, id)};
    if (row == queue_.end() || queue_.size() < 2)
        return std::nullopt;
    const auto next{std::ranges::find_if(std::next(row), queue_.end(),
                                         [](const PlaybackQueueEntry& entry) { return !entry.unavailable_; })};
    if (next != queue_.end())
        return id(*next);
    if (snapshot_.repeat_ == domain::RepeatMode::All)
    {
        const auto first =
            std::ranges::find_if(queue_.begin(), row, [](const auto& entry) { return !entry.unavailable_; });
        if (first != row)
            return id(*first);
    }
    auto remaining = queue_ | std::views::filter([&](const auto& entry) { return entry.item_.queueItem_ != item; });
    return id(*std::ranges::max_element(remaining, {}, &PlaybackQueueEntry::listPosition_));
}

PlayerResult PlayerService::select_queued_item(domain::QueueItemId id, bool play)
{
    const auto selected{
        std::ranges::find(queue_, id, [](const PlaybackQueueEntry& entry) { return entry.item_.queueItem_; })};
    if (selected == queue_.end())
        return invalid_state(snapshot_, "player.queue_item_not_found");
    const bool silent{snapshot_.state_ == PlaybackState::Idle || snapshot_.state_ == PlaybackState::Stopped};
    return load_item(selected->item_,
                     play || (!silent && snapshot_.intent_ == PlaybackIntent::Play) ? PlaybackState::Resolving
                     : silent                                                       ? PlaybackState::Stopped
                                                                                    : PlaybackState::Paused,
                     std::nullopt);
}

PlayerResult PlayerService::navigate_previous()
{
    const auto target{navigation_target(true)};
    if (!target)
        return invalid_state(snapshot_, "player.no_previous_item");
    if (target != snapshot_.currentItem_)
        return select_queued_item(*target);
    if (snapshot_.canSeek_)
        return seek_to(0);
    const auto state{snapshot_.state_ == PlaybackState::Stopped  ? PlaybackState::Stopped
                     : snapshot_.intent_ == PlaybackIntent::Play ? PlaybackState::Resolving
                                                                 : PlaybackState::Paused};
    return load_item(*item_, state, std::nullopt);
}

std::optional<domain::QueueItemId> PlayerService::natural_target() const noexcept
{
    const auto current =
        std::ranges::find(queue_, snapshot_.currentItem_, [](const auto& entry) { return entry.item_.queueItem_; });
    if (current == queue_.end())
        return std::nullopt;
    return snapshot_.repeat_ == domain::RepeatMode::One && !current->unavailable_ ? snapshot_.currentItem_
                                                                                  : navigation_target();
}

void PlayerService::settle_natural_end() noexcept
{
    const bool hasNext{natural_target().has_value()};
    stop_playback();
    if (hasNext)
    {
        /* en: The owner commits the successor before opening it, so EOF cannot race a rejected queue write.
         * zh_CN: 拥有者提交后继项后才开流，避免曲终在队列写入被拒时抢先切歌。 */
        snapshot_.state_  = PlaybackState::Ended;
        snapshot_.intent_ = PlaybackIntent::Play;
    }
}

bool PlayerService::awaiting_restore_resolution() const noexcept
{
    return restoreCheckpoint_ && !snapshot_.pendingSourceSwitch_ && !restoreRequest_;
}

/* A release discards the physical attempt, not the user's uncompleted navigation. */
void PlayerService::begin_attempt()
{
    domain::CancellationToken nextCancellation;
    operationCancellation_.cancel();
    snapshot_.pendingPauseRequest_.reset();
    reset_attempt_observations();
    /* Unattributed legacy output may report progress, but another input cannot inherit it. */
    if (!recovery_.timeline_ && !restoreCheckpoint_)
        recovery_.positionMs_ = 0;
    if (snapshot_.pendingSourceSwitch_)
    {
        snapshot_.pendingSourceSwitch_->verified_.reset();
    }
    operationCancellation_ = std::move(nextCancellation);
    operationDeadline_     = domain::SteadyTimePoint::max();
    snapshot_.operation_   = domain::OperationId{domain::Uuid::random_v4()};
    if (!snapshot_.session_)
    {
        snapshot_.session_ = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    }
    ++snapshot_.generation_;
    snapshot_.state_            = snapshot_.pendingSourceSwitch_                   ? PlaybackState::Switching
                                  : pendingSeek_ && !awaiting_restore_resolution() ? PlaybackState::Seeking
                                                                                   : PlaybackState::Resolving;
    snapshot_.positionMs_       = navigation_position().positionMs_;
    snapshot_.pipelineRetained_ = false;
    snapshot_.bufferedMs_       = 0;
    snapshot_.error_.reset();
}

void PlayerService::request_output_pause() noexcept
{
    /* The output can accept a pause even if its buffering notification is still queued. */
    if (pendingOutputStart_)
    {
        snapshot_.pipelineRetained_ = true;
    }
    if (snapshot_.pipelineRetained_ && !snapshot_.pendingPauseRequest_)
    {
        snapshot_.pendingPauseRequest_ = PauseRequestId{snapshot_.revision_ + 1};
    }
}

std::optional<std::uint32_t> PlayerService::seek_duration() const noexcept
{
    /* A physical start can precede its buffering notification. Do not publish it just to bound a step. */
    if (pendingOutputStart_ && pendingOutputStart_->start_.source_)
    {
        const auto& source = *pendingOutputStart_->start_.source_;
        if (!item_->source_ || !source.same_media(*item_->source_))
        {
            const auto hint = duration_hint(*item_, source);
            if (source.edition_.extent_ != domain::MediaExtent::Preview && hint && recovery_.positionMs_ > *hint)
                return std::nullopt; /* Output on this edition already disproved its catalogue duration. */
            return hint;
        }
    }
    return snapshot_.durationMs_;
}

PlayerResult PlayerService::seek_to(std::uint32_t targetMs)
{
    if (!snapshot_.canSeek_)
    {
        return invalid_state(snapshot_, "player.seek_unavailable");
    }
    targetMs            = clamp_to_duration(targetMs, seek_duration());
    const bool released = snapshot_.state_ == PlaybackState::Paused && !snapshot_.session_;
    if (released)
    {
        const bool sameEnd = snapshot_.durationMeasured_ && snapshot_.durationMs_ == targetMs;
        if (!pendingSeek_ && targetMs == recovery_.positionMs_ && (!snapshot_.atConfirmedEnd_ || sameEnd))
        {
            return snapshot_;
        }
    }
    else
    {
        install_pending_start(); /* A superseding seek keeps the already landed binding and recovery position. */
    }
    const auto origin = seek_origin(); /* Freeze the meaning of targetMs before invalidating the attempt. */
    discard_pending_navigation();
    if (origin)
        targetMs = clamp_to_duration(targetMs, origin->source_.edition_.previewEndMs_);
    if (released)
    {
        recovery_ = {targetMs, origin};
        restore_uncommitted_duration();
    }
    else
    {
        pendingSeek_ = MediaPosition{targetMs, origin};
        begin_attempt();
    }
    snapshot_.atConfirmedEnd_ = false;
    snapshot_.positionMs_     = targetMs;
    snapshot_.userInitiated_  = true;
    commit_change();
    return snapshot_;
}

PlayerResult PlayerService::switch_source(const SwitchSourceCommand& command)
{
    if (!item_)
    {
        return invalid_state(snapshot_, "player.source_switch_unavailable");
    }
    if (command.expectedItem_ != snapshot_.currentItem_)
    {
        return snapshot_; /* Selection dialog belonged to another item. */
    }
    if (command.mode_ != SwitchStartMode::FromStart && command.mode_ != SwitchStartMode::FromCurrentPosition)
    {
        return invalid_argument(snapshot_, "player.invalid_switch_start_mode");
    }
    const auto& pending = snapshot_.pendingSourceSwitch_;
    if (!pending && snapshot_.state_ != PlaybackState::Playing && snapshot_.state_ != PlaybackState::Paused &&
        snapshot_.state_ != PlaybackState::Failed)
    {
        return invalid_state(snapshot_, "player.source_switch_unavailable");
    }
    if (pending && pending->target_ == command.target_ && pending->mode_ == command.mode_ &&
        pending->exactVariant_ == command.exactVariant_)
    {
        return snapshot_;
    }
    const bool retry = snapshot_.state_ == PlaybackState::Failed;
    install_pending_start();
    discard_pending_navigation();
    snapshot_.pendingSourceSwitch_ = PendingSourceSwitch{
        command.target_, command.mode_, command.mode_ == SwitchStartMode::FromStart ? 0U : recovery_.positionMs_,
        std::nullopt, command.exactVariant_};
    begin_attempt();
    if (retry)
    {
        snapshot_.intent_ = PlaybackIntent::Play;
    }
    snapshot_.userInitiated_ = true;
    commit_change();
    return snapshot_;
}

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
                pending->verified_ =
                    VerifiedSourceSwitch{value.source_, SourceSwitchPermit{domain::Uuid::random_v4()}, now};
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
    resolvedThisAttempt_        = source;
    if (restoring)
    {
        /* This is a saved offset on the verified timeline, not a slider request bounded by catalog duration. */
        restoreRequest_ = RestoreRequestId{domain::Uuid::random_v4()};
        recovery_       = {restoreCheckpoint_->positionMs_, SeekTimeline{source}};
        if (!pendingSeek_)
            pendingSeek_ = recovery_;
        if (snapshot_.state_ == PlaybackState::Resolving)
            snapshot_.state_ = PlaybackState::Seeking;
    }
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
        begin_attempt();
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

PlaybackEventContext PlayerService::event_context() const noexcept
{
    return PlaybackEventContext{
        .operation_    = snapshot_.operation_,
        .session_      = snapshot_.session_.value_or(domain::PlaybackSessionId{domain::Uuid::random_v4()}),
        .generation_   = snapshot_.generation_,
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
