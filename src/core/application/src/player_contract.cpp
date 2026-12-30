module ToneFerry.Core.Application;

import :PlayerTransitions;
import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::application
{
using namespace player_detail;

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
                    const auto ids = prepare_attempt(snapshot_.session_);
                    if (!ids)
                        return id_failure(snapshot_);
                    const bool freshSelection =
                        (snapshot_.state_ == PlaybackState::Stopped || snapshot_.state_ == PlaybackState::Failed) &&
                        recovery_.positionMs_ == 0;
                    if (freshSelection && recovery_.timeline_)
                    {
                        recovery_ = {};
                        restore_uncommitted_duration();
                    }
                    begin_attempt(*ids);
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
                if (!pendingSeek_ && !recovery_.timeline_)
                    return invalid_state(snapshot_, "player.reopen_paused_seek_unavailable");
                const auto ids = prepare_attempt();
                if (!ids)
                    return id_failure(snapshot_);
                if (!pendingSeek_)
                    pendingSeek_ = recovery_;
                begin_attempt(*ids);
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
                /* en: A successor may require fresh IDs. Do not erase the current row until selection succeeds.
                 * zh_CN: 选中后继可能需要新标识，成功前保留当前队列项。 */
                if (hasSuccessor && target)
                {
                    auto selected = select_queued_item(*target);
                    if (!selected)
                        return selected;
                    queue_.erase(found);
                    refresh_capabilities();
                    return snapshot_;
                }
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
                    stop_playback();
                    return select_queued_item(*target);
                }
                clear_queue();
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
    const auto ids             = playImmediately ? prepare_attempt() : std::nullopt;
    if (playImmediately && !ids)
        return id_failure(snapshot_);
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
    if (ids)
    {
        snapshot_.operation_ = ids->operation_;
        snapshot_.session_   = ids->session_;
        if (snapshot_.generation_ == 0)
            snapshot_.generation_ = 1;
    }
    snapshot_.pipelineRetained_ = false;
    operationCancellation_      = domain::CancellationToken{};
    operationDeadline_          = domain::SteadyTimePoint::max();
    commit_change();
    return snapshot_;
}

void PlayerService::clear_queue() noexcept
{
    queue_.clear();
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

std::optional<PlayerService::AttemptIds>
PlayerService::prepare_attempt(std::optional<domain::PlaybackSessionId> session) noexcept
{
    /* en: Acquire both IDs before cancelling the live attempt or changing any navigation state.
     * zh_CN: 必须先备齐两个标识，再取消原尝试或修改导航状态。 */
    const auto operation = try_player_id<domain::OperationId>();
    if (!operation)
        return std::nullopt;
    if (!session)
        session = try_player_id<domain::PlaybackSessionId>();
    if (!session)
        return std::nullopt;
    return AttemptIds{*operation, *session};
}

/* en: A release discards the physical attempt but preserves pending navigation.
 * zh_CN: 释放管线会丢弃本次物理尝试，但保留尚未完成的导航。 */
void PlayerService::begin_attempt(AttemptIds ids)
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
    snapshot_.operation_   = ids.operation_;
    snapshot_.session_     = ids.session_;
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
    const auto ids      = released ? std::nullopt : prepare_attempt(snapshot_.session_);
    if (!released && !ids)
        return id_failure(snapshot_);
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
        begin_attempt(*ids);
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
    const auto ids = prepare_attempt(snapshot_.session_);
    if (!ids)
        return id_failure(snapshot_);
    const bool retry = snapshot_.state_ == PlaybackState::Failed;
    install_pending_start();
    discard_pending_navigation();
    snapshot_.pendingSourceSwitch_ = PendingSourceSwitch{
        command.target_, command.mode_, command.mode_ == SwitchStartMode::FromStart ? 0U : recovery_.positionMs_,
        std::nullopt, command.exactVariant_};
    begin_attempt(*ids);
    if (retry)
    {
        snapshot_.intent_ = PlaybackIntent::Play;
    }
    snapshot_.userInitiated_ = true;
    commit_change();
    return snapshot_;
}

} /* namespace tone_ferry::core::application */
