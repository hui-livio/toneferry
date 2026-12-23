module ToneFerry.Platform.Arch.LocalPlaybackSession;

import :Services;
import :State;
import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Core.Data;
import ToneFerry.Platform.Arch.Detail.DatabaseCall;
import ToneFerry.Platform.Arch.LocalFileHost;
import ToneFerry.Platform.Arch.LocalLyrics;
import ToneFerry.Platform.Arch.LocalLyricsCache;
import ToneFerry.Platform.FFmpeg.LocalFlacDecoder;
import ToneFerry.Platform.QuickJS;

namespace tone_ferry::platform::arch
{
app::Status LocalPlaybackSession::Impl::play_restored(bool resumeSaved)
{
    const auto  snapshot{player_.snapshot()};
    const auto* saved{find_queue_item(snapshot.currentItem_)};
    if (closing_ || !root_.accepts_commands() || queueEditPending_ || stopError_ || track_ || !saved ||
        queue_->current_ != snapshot.currentItem_ ||
        (snapshot.state_ != app::PlaybackState::Paused && snapshot.state_ != app::PlaybackState::Failed))
        return failure(domain::ErrorCode::InvalidState, "local_playback.saved_item_unavailable");
    if (resumeSaved && snapshot.atConfirmedEnd_)
        return resume();
    if (resumeSaved && (snapshot.state_ != app::PlaybackState::Paused || !snapshot.positionMs_))
        return failure(domain::ErrorCode::InvalidState, "local_playback.saved_item_unavailable");
    if (local_source_state() != app::PluginViewState::Enabled)
        return failure(domain::ErrorCode::ProviderUnavailable, "local_playback.provider_unavailable");
    const auto played{resumeSaved ? player_.handle(app::PlayCommand{})
                                  : player_.handle(app::LoadCommand{playback_item(*saved), true})};
    if (!played)
        return std::unexpected{played.error().error_};
    releasedTrack_.reset();
    return start_queued(*saved, resumeSaved, false);
}

app::Status LocalPlaybackSession::Impl::pause()
{
    const auto snapshot{player_.snapshot()};
    if (!closing_ && track_ && !track_->attempt_.cancellation_.is_cancelled() &&
        snapshot.state_ == app::PlaybackState::Paused && snapshot.session_)
    {
        if (std::exchange(track_->resumeAfterPause_, std::nullopt))
            return {};
        const auto control{track_->control_.load()};
        if (control == Control::ResumeRequested || control == Control::Resumed)
        {
            /* en: Audio may already have restarted. Settle that receipt before requesting another pause.
             * zh_CN: 音频可能已经恢复。先结算本次回执，再请求下一次暂停。 */
            track_->pauseAfterResume_ = true;
            return {};
        }
    }
    const bool opening{snapshot.state_ == app::PlaybackState::Resolving ||
                       snapshot.state_ == app::PlaybackState::Buffering};
    if (closing_ || !track_ || pendingSeek_ || track_->control_.load() != Control::Running ||
        !(snapshot.state_ == app::PlaybackState::Playing ||
          (opening && (!track_->targetMs_ || snapshot.pipelineRetained_))))
    {
        return failure(domain::ErrorCode::InvalidState, "local_playback.pause_unavailable");
    }
    return root_.dispatch([this] -> app::Status {
        auto paused{player_.handle(app::PauseCommand{})};
        if (!paused)
        {
            return std::unexpected(std::move(paused.error().error_));
        }
        track_->control_.store(Control::PauseRequested);
        return {};
    });
}

app::Status LocalPlaybackSession::Impl::seek(std::variant<std::uint32_t, app::SeekByCommand> request,
                                             std::optional<domain::QueueItemId>              expectedItem)
{
    const auto before{player_.snapshot()};
    if (expectedItem && expectedItem != before.currentItem_)
        return {};
    if (closing_ || queueEditPending_ || pendingSeek_ || pendingQueued_ ||
        local_source_state() != app::PluginViewState::Enabled)
        return failure(domain::ErrorCode::InvalidState, "local_playback.seek_unavailable");
    if (before.state_ != app::PlaybackState::Playing && before.state_ != app::PlaybackState::Paused)
        return failure(domain::ErrorCode::InvalidState, "local_playback.seek_unavailable");
    const auto& track{track_ ? track_ : releasedTrack_};
    if (!track || !track->durationMs_ || track->savingItem_ || track->itemSaveError_ ||
        (track_ && track->control_ != Control::Running && track->control_ != Control::Paused))
        return failure(domain::ErrorCode::InvalidState, "local_playback.seek_unavailable");
    /* en: Sample before comparing revisions: a clock update alone must not restart the audio pipeline.
       zh_CN: 在比较修订号前交付时钟采样，避免仅因时钟更新而重启音频管线。 */
    const auto* relative{std::get_if<app::SeekByCommand>(&request)};
    if (relative && track_ && !accept_checkpoint_clock(*track_, take_clock_sample(*track_)))
        return failure(domain::ErrorCode::InvalidState, "local_playback.seek_unavailable");
    const auto revision{player_.snapshot().revision_};
    auto sought{relative
                    ? player_.handle(*relative)
                    : player_.handle(app::SeekCommand{
                          std::min(std::get<std::uint32_t>(request), track->durationMs_.load()), before.currentItem_})};
    if (!sought)
        return std::unexpected{std::move(sought.error().error_)};
    if (sought->revision_ == revision)
        return {};
    const auto target{sought->positionMs_};
    if (track_)
    {
        /* en: The old Audio task keeps the device until its stop completion.
         * zh_CN: 旧 Audio 任务在停止完成前继续占有设备。 */
        pendingSeek_ = target;
        return {};
    }
    auto opened{player_.handle(app::ReopenPausedCommand{})};
    if (!opened)
        return std::unexpected{std::move(opened.error().error_)};
    return restart_track(std::exchange(releasedTrack_, {}), target);
}

app::Status LocalPlaybackSession::Impl::resume()
{
    const auto snapshot{player_.snapshot()};
    if (closing_ || queueEditPending_ || local_source_state() != app::PluginViewState::Enabled)
        return failure(domain::ErrorCode::InvalidState, "local_playback.resume_unavailable");
    if (snapshot.state_ == app::PlaybackState::Idle || snapshot.state_ == app::PlaybackState::Stopped ||
        snapshot.state_ == app::PlaybackState::Failed)
    {
        const auto target{snapshot.currentItem_ ? snapshot.currentItem_ : player_.navigation_target()};
        return target ? play_queued(*target) : failure(domain::ErrorCode::InvalidState, "queue.itemNotFound");
    }
    if (snapshot.state_ != app::PlaybackState::Paused)
        return failure(domain::ErrorCode::InvalidState, "local_playback.resume_unavailable");
    if (snapshot.pendingPauseRequest_)
    {
        /* en: MPRIS can see Paused before Audio stops. Keep PauseRequested intact until the owner
         * settles its receipt. An opening track without a clock still has to finish preparation.
         * zh_CN: 音频暂停前 MPRIS 已可见 Paused。拥有者处理回执前不得覆盖 PauseRequested，
         * 尚无时钟的打开中曲目仍须完成准备。 */
        if (!track_ || !snapshot.session_ || track_->attempt_.cancellation_.is_cancelled() ||
            track_->attempt_.generation_ != snapshot.generation_ || snapshot.intent_ != app::PlaybackIntent::Pause)
            return failure(domain::ErrorCode::InvalidState, "local_playback.resume_unavailable");
        track_->resumeAfterPause_ = snapshot.pendingPauseRequest_;
        return {};
    }
    if (!snapshot.session_)
    {
        if (snapshot.atConfirmedEnd_)
        {
            const auto resumed{player_.handle(app::ResumeCommand{})};
            if (!resumed)
                return std::unexpected{resumed.error().error_};
            if (releasedTrack_ && releasedTrack_->queueRevision_)
                save_terminal_checkpoint(app::PlaybackCheckpoint::capture(player_), *releasedTrack_->queueRevision_);
            releasedTrack_.reset();
            return {};
        }
        if (releasedTrack_ && releasedTrack_->interrupted_)
        {
            /* en: Before the first frame there is no timeline for a seek. Retry the authorized asset from
             * the beginning, including temporary selections without a queue row.
             * zh_CN: 首帧前尚无可定位的时间线。对已授权资产从头重试，包括没有队列记录的临时选曲。 */
            std::optional<std::uint32_t> target;
            if (releasedTrack_->checkpoint_ || releasedTrack_->targetMs_)
            {
                if (auto opened{player_.handle(app::ReopenPausedCommand{})}; !opened)
                    return std::unexpected{opened.error().error_};
                target = snapshot.positionMs_;
            }
            if (auto resumed{player_.handle(app::ResumeCommand{})}; !resumed)
                return std::unexpected{resumed.error().error_};
            return restart_track(std::exchange(releasedTrack_, {}), target);
        }
        const auto* saved{find_queue_item(snapshot.currentItem_)};
        if (!saved)
            return failure(domain::ErrorCode::InvalidState, "local_playback.saved_item_unavailable");
        if (snapshot.positionMs_ && !track_)
            return play_restored(true);
        return apply_queued_selection(*saved, true);
    }
    if (track_ && !track_->attempt_.cancellation_.is_cancelled() && std::exchange(track_->pauseAfterResume_, false))
        return {};
    if (!track_ || track_->control_.load() != Control::Paused || track_->attempt_.cancellation_.is_cancelled())
        return failure(domain::ErrorCode::InvalidState, "local_playback.resume_unavailable");
    track_->control_.store(Control::ResumeRequested);
    return {};
}

app::Status LocalPlaybackSession::Impl::stop()
{
    const auto snapshot{player_.snapshot()};
    if (closing_ || snapshot.state_ == app::PlaybackState::Idle || snapshot.state_ == app::PlaybackState::Stopped)
        return failure(domain::ErrorCode::InvalidState, "local_playback.nothing_to_stop");
    return root_.dispatch([this] -> app::Status {
        pendingSeek_.reset();
        pendingQueued_.reset();
        pendingFile_.reset();
        auto stopped{player_.handle(app::StopCommand{})};
        if (!stopped)
            return std::unexpected{std::move(stopped.error().error_)};
        if (auto released{std::exchange(releasedTrack_, {})}; released && released->queueRevision_)
            save_terminal_checkpoint(app::PlaybackCheckpoint::capture(player_), *released->queueRevision_);
        finished_ = false;
        return {};
    });
}

app::Status LocalPlaybackSession::Impl::restart_track(std::shared_ptr<Track> track, std::optional<std::uint32_t> target)
{
    track->host_->release_operation_refs(*track->attempt_.operation_);
    const auto deadline{track->attempt_.deadline_};
    track->attempt_           = player_.event_context();
    track->attempt_.deadline_ = deadline;
    track->targetMs_          = target;
    track->restoreRequest_.reset();
    track->positionMs_ = target.value_or(0);
    track->startReady_ = false;
    track->checkpoint_.reset();
    track->resumeAfterPause_.reset();
    track->pauseAfterResume_ = false;
    track->preciseDrain_     = false;
    track->interrupted_      = false;
    track->appliedGain_      = -1.0F;
    track->clockSample_.reset();
    track->nextWrite_ = domain::SteadyTimePoint::max();
    track->lastQueuedPosition_.reset();
    track->stream_.reset();
    track->control_ =
        player_.snapshot().intent_ == app::PlaybackIntent::Pause ? Control::PauseRequested : Control::Running;
    return submit(std::move(track), std::nullopt);
}

void LocalPlaybackSession::Impl::publish_start()
{
    /* en: The Audio start record is immutable once published; only completion reads the final clock.
     * zh_CN: Audio 起播记录发布后不再改写；最终时钟只在任务完成后读取。 */
    if (!track_->startReady_.exchange(false, std::memory_order_acquire))
        return;
    const auto started{player_.handle(track_->checkpoint_->start_)};
    if (!started || !started->session_ ||
        (started->state_ != app::PlaybackState::Playing && started->state_ != app::PlaybackState::Paused))
        return;
    if (auto selection{std::exchange(track_->newItem_, std::nullopt)})
        save_new_item(track_, *selection);
    else
        arm_checkpoints(*track_);
    if (started->track_ && (track_->savingItem_ || track_->queueRevision_) &&
        !std::exchange(track_->historyObserved_, true))
    {
        /* en: Queue the receipt behind the selection write and keep it independent of later seeks or stops.
         * zh_CN: 在选件写入之后排队记录起播，后续定位或停止不取消这笔记录。 */
        const LocalPlayStart start{*started->session_, *started->track_, track_->source().id_};
        try
        {
            auto posted{root_.post(
                app::WorkerDomain::Database, operation(domain::SteadyTimePoint::clock::now() + 5s),
                [this, start](const domain::OperationContext&, std::stop_token) {
                    return services_.record_play(start);
                },
                [this, start](domain::OperationId, app::Status status) noexcept {
                    if (status)
                        return;
                    /* en: Quiesce cancels queued work. Only an unstarted receipt is eligible for the final save.
                     * zh_CN: 关停会取消排队任务。只有尚未执行的起播记录可在最终保存时补写。 */
                    if (closing_ && status.error().code_ == domain::ErrorCode::Cancelled)
                    {
                        try
                        {
                            services_.stage_final_play(start);
                            return;
                        }
                        catch (...)
                        {
                            std::clog << "ToneFerry: library.record_stage_failed\n";
                        }
                    }
                    std::clog << "ToneFerry: " << status.error().messageKey_ << '\n';
                })};
            if (!posted)
                std::clog << "ToneFerry: library.record: " << posted.error().messageKey_ << '\n';
        }
        catch (...)
        {
            std::clog << "ToneFerry: library.record_dispatch_failed\n";
        }
    }
}

void LocalPlaybackSession::Impl::arm_checkpoints(Track& track) noexcept
{
    if (track.can_checkpoint())
        track.nextWrite_ = domain::SteadyTimePoint::clock::now() +
                           (track.targetMs_ && !track.restoreRequest_ ? 0s : kCheckpointInterval);
}

void LocalPlaybackSession::Impl::save_new_item(const std::shared_ptr<Track>& track, const NewQueueItem& selection)
{
    /* en: Only a Core-accepted first frame makes a new current item durable. Audio does not wait for SQLite;
     * a fast completion waits for the write result on the owner, not on the producer.
     * zh_CN: 仅 Core 接纳首帧后才持久化新当前项。Audio 不等待 SQLite；快速播完时由拥有者等待写入结果。 */
    try
    {
        auto context{operation(domain::SteadyTimePoint::clock::now() + 5s, track->attempt_.cancellation_.child())};
        context.provider_ = domain::ProviderId{std::string{plugin::kOfficialLocalPluginId}};
        const auto reply{std::make_shared<std::optional<data::LocalQueueSnapshot>>()};
        auto       queued{root_.post(
            app::WorkerDomain::Database, context,
            [this, selection, asset = *track->asset_, source = track->source().id_,
             following = std::move(track->followingAssets_), metadata = std::move(track->metadata_),
             reply](const domain::OperationContext& current, std::stop_token stop) -> app::Status {
                const std::stop_callback cancel{stop, [&current] { current.cancellation_.cancel(); }};
                auto saved{services_.insert_selection(selection.item_, asset, source, selection.expectedRevision_,
                                                      current, data::LocalQueueInsertMode::PlayNow, following,
                                                      metadata)};
                if (!saved)
                    return std::unexpected{std::move(saved.error())};
                reply->emplace(std::move(*saved));
                return {};
            },
            [this, track, reply](domain::OperationId, app::Status saved) noexcept {
                track->savingItem_ = false;
                if (saved)
                {
                    track->queueRevision_ = (**reply).revision_;
                    commit_queue(std::move(**reply));
                    if (track == track_ && !closing_ && !track->attempt_.cancellation_.is_cancelled())
                        arm_checkpoints(*track);
                }
                else
                {
                    track->itemSaveError_.emplace(std::move(saved.error()));
                    track->ioCancellation_.cancel();
                }
                if (auto played{std::exchange(track->deferredAudio_, std::nullopt)})
                    finish(*track, std::move(*played));
            })};
        if (queued)
        {
            track->savingItem_ = true;
            return;
        }
        track->itemSaveError_.emplace(std::move(queued.error()));
    }
    catch (...)
    {
        track->itemSaveError_.emplace(failure(domain::ErrorCode::Internal, "queue.write").error());
    }
    track->ioCancellation_.cancel();
}

std::optional<audio::AudioClockSnapshot> LocalPlaybackSession::Impl::take_clock_sample(Track& track)
{
    const std::scoped_lock lock{track.clockMutex_};
    return std::exchange(track.clockSample_, std::nullopt);
}

bool LocalPlaybackSession::Impl::accept_checkpoint_clock(const Track&                                    track,
                                                         const std::optional<audio::AudioClockSnapshot>& sample)
{
    const auto observed{sample ? player_.handle(app::PlaybackClockUpdated{track.attempt_, *sample})
                               : app::PlayerResult{player_.snapshot()}};
    return observed && observed->state_ != app::PlaybackState::Failed;
}

app::Status LocalPlaybackSession::Impl::queue_checkpoint(const app::PlaybackCheckpoint&  playback,
                                                         domain::AggregateRevision       revision,
                                                         const domain::OperationContext& context,
                                                         app::DomainCompletion           completion)
{
    if (!playback.item_ || !playback.track_)
        return failure(domain::ErrorCode::InvalidState, "local_playback.no_checkpoint_item");
    /* en: Database serializes writes; a cancelled generation is checked again inside the transaction.
     * zh_CN: Database 串行写入；事务内再次检查该播放代次是否已取消。 */
    return root_.post(
        app::WorkerDomain::Database, context,
        [this, item = data::LocalQueueItem{*playback.item_, *playback.track_}, revision,
         saved = playback.position_](const domain::OperationContext& current, std::stop_token stop) {
            const std::stop_callback cancelled{stop, [&current] { current.cancellation_.cancel(); }};
            return services_.write_checkpoint(item, revision, saved, current.deadline_,
                                              current.cancellation_.observe());
        },
        std::move(completion));
}

void LocalPlaybackSession::Impl::save_terminal_checkpoint(const app::PlaybackCheckpoint& playback,
                                                          domain::AggregateRevision      revision) noexcept
{
    /* en: The last write for the one persisted item outlives playback cancellation. Keep it staged until
     * the database acknowledges it so shutdown can finish a write cancelled during quiesce.
     * zh_CN: 唯一持久化项的末次写入不随播放取消。收到数据库确认前保留待写值，以便关停续办收尾时取消的写入。 */
    if (!closing_)
    {
        try
        {
            const auto context{operation(domain::SteadyTimePoint::clock::now() + 5s)};
            services_.stage_final_playback(playback, revision, context.operationId_);
            static_cast<void>(queue_checkpoint(playback, revision, context,
                                               [this](domain::OperationId write, app::Status status) noexcept {
                                                   if (status)
                                                       services_.acknowledge_final_playback(write);
                                               }));
            return;
        }
        catch (...)
        {
            /* en: A failed post must not discard the final write or abort audio teardown.
             * zh_CN: 投递失败不得丢弃最终写入或中断音频收尾。 */
        }
    }
    services_.stage_final_playback(playback, revision);
}

void LocalPlaybackSession::Impl::save_running_checkpoint()
{
    auto& track{*track_};
    if (!track.queueRevision_ || track.attempt_.cancellation_.is_cancelled())
        return;
    track.nextWrite_ = domain::SteadyTimePoint::clock::now() + kCheckpointInterval;
    if (!accept_checkpoint_clock(track, take_clock_sample(track)))
        return;
    const auto playback{app::PlaybackCheckpoint::capture(player_)};
    if (!playback.item_ || !playback.track_)
        return;
    const auto position{playback.position_ ? playback.position_->positionMs_ : 0};
    if (track.lastQueuedPosition_ == position)
        return;
    const auto context{operation(domain::SteadyTimePoint::clock::now() + 5s, track.attempt_.cancellation_.child())};
    const auto queuedWrite{queue_checkpoint(
        playback, *track.queueRevision_, context,
        [this, generation = track.attempt_.generation_, position](domain::OperationId, app::Status status) noexcept {
            if (!status && track_ && track_->attempt_.generation_ == generation &&
                track_->lastQueuedPosition_ == position)
                track_->lastQueuedPosition_.reset();
        })};
    if (queuedWrite)
        track.lastQueuedPosition_ = position;
}

app::Status LocalPlaybackSession::Impl::submit(std::shared_ptr<Track>                    track,
                                               std::optional<plugin::LocalFileSelection> selection,
                                               std::optional<core::data::LocalQueueItem> restored, bool resumeSaved,
                                               bool sealFromStart)
{
    const auto options    = player_.snapshot();
    track->requestedGain_ = options.muted_ ? 0.0F : options.volume_;
    const auto& attempt{track->attempt_};
    track->ioCancellation_ = attempt.cancellation_.child();
    const domain::OperationContext context{.operationId_        = *attempt.operation_,
                                           .playbackSessionId_  = attempt.session_,
                                           .playbackGeneration_ = attempt.generation_,
                                           .deadline_           = attempt.deadline_,
                                           .cancellation_       = track->ioCancellation_,
                                           .retryBudget_        = {},
                                           .provider_ =
                                               domain::ProviderId{std::string{plugin::kOfficialLocalPluginId}}};

    finished_ = false;
    /* en: Authorize and resolve on Plugin; the worker only receives scoped references.
 * zh_CN: 在 Plugin 域授权和解析；Worker 只接收作用域受限的引用。
 */
    auto admitted{root_.post(
        app::WorkerDomain::Plugin, context,
        [this, track, selection = std::move(selection), restored, resumeSaved,
         sealFromStart](const domain::OperationContext& current, std::stop_token stop) -> app::Status {
            const std::stop_callback cancel{stop, [&current] { current.cancellation_.cancel(); }};
            if (auto ready{services_.ensure_provider(current)}; !ready)
            {
                return ready;
            }
            if (restored)
            {
                /* en: Re-read routing at the click, then reissue only within the signed local provider's scope.
                 * zh_CN: 点击后重读来源路由，仅在已验签的本地 Provider 作用域内重签引用。 */
                auto queue{services_.read_queue(current)};
                if (!queue)
                    return std::unexpected{std::move(queue.error())};
                const auto item{std::ranges::find(queue->items_, restored->id_, &core::data::LocalQueueItem::id_)};
                if (queue->current_ != restored->id_ || item == queue->items_.end() || *item != *restored ||
                    !item->selection_ || item->selection_->provider_ != *current.provider_)
                    return failure(domain::ErrorCode::NotFound, "local_playback.saved_source_unavailable");
                const auto& selected{*item->selection_};
                const auto  asset{domain::Uuid::parse(selected.stableId_)};
                if (!asset || asset->to_string() != selected.stableId_)
                    return failure(domain::ErrorCode::NotFound, "local_playback.saved_source_unavailable");
                track->asset_.emplace(*asset);
                track->sourceId_         = selected.source_;
                track->resolvedRevision_ = queue->revision_;
            }
            auto& provider{services_.provider()};
            auto  reference = [&]() -> domain::Result<plugin::AssetRef> {
                if (!selection)
                {
                    return track->host_->reissue_asset_ref(*track->asset_, current);
                }
                auto grant{track->host_->authorize(*selection, current)};
                if (!grant)
                {
                    return std::unexpected(std::move(grant.error()));
                }
                track->asset_ = grant->asset_;
                auto imported{provider.import_local(*track->host_, grant->assetRef_, current)};
                if (!imported)
                {
                    services_.discard_failed_provider(imported.error().code_);
                    return std::unexpected(std::move(imported.error()));
                }
                if (track->newItem_)
                {
                    auto metadata{import_metadata(*track->host_, grant->assetRef_, current)};
                    if (!metadata)
                        return std::unexpected(std::move(metadata.error()));
                    track->metadata_.push_back(std::move(*metadata));
                }
                return std::move(grant->assetRef_);
            }();
            if (!reference)
            {
                return std::unexpected(std::move(reference.error()));
            }
            /* en: Import each explicit selection on Plugin before preparing audio. Only the first file
             * starts playback. Its first-frame receipt commits the ordered asset IDs in one transaction.
             * zh_CN: 在 Plugin 域逐个导入明确选择的文件，再准备首曲音频。只有首曲起播，
             * 首帧回执在同一事务中提交有序的资产标识。 */
            for (auto& path : std::exchange(track->followingFiles_, {}))
            {
                auto       host{services_.make_track_host(LocalFileLifetime::UserSelection, true)};
                const auto name{path.filename().string()};
                auto       grant{host->authorize({std::move(path), name, std::nullopt}, current)};
                if (!grant)
                    return std::unexpected{std::move(grant.error())};
                if (auto imported{provider.import_local(*host, grant->assetRef_, current)}; !imported)
                {
                    services_.discard_failed_provider(imported.error().code_);
                    return std::unexpected{std::move(imported.error())};
                }
                auto metadata{import_metadata(*host, grant->assetRef_, current)};
                if (!metadata)
                    return std::unexpected(std::move(metadata.error()));
                track->metadata_.push_back(std::move(*metadata));
                track->followingAssets_.push_back(grant->asset_);
            }
            auto resolved{provider.resolve_playback(*track->host_, *reference, current)};
            if (!resolved)
            {
                services_.discard_failed_provider(resolved.error().code_);
                return std::unexpected(std::move(resolved.error()));
            }
            /* en: Redeem and recheck the persisted grant on Plugin before Audio receives the independent stream.
             * zh_CN: 在 Plugin 域兑换引用并复验持久化授权，再将独立文件流交给 Audio。 */
            auto stream{track->host_->open_stream(*resolved, current)};
            if (!stream)
                return std::unexpected{std::move(stream.error())};
            const auto size{(*stream)->capabilities().size_};
            const bool versionLocal{((restored && sealFromStart) || track->newItem_) && size &&
                                    *size <= kLocalMediaSnapshotLimit};
            if (resumeSaved || track->version_ || versionLocal)
            {
                auto frozen{snapshot_local_media(std::move(*stream), current)};
                if (!frozen)
                    return std::unexpected{std::move(frozen.error())};
                /* en: A later seek reopens the file; never label new bytes with the already bound version.
                 * zh_CN: 后续定位会重新开流，不能用已绑定的版本键标记新的字节。 */
                if (track->version_ && *track->version_ != frozen->version_)
                    return failure(domain::ErrorCode::ResolveFailed, "player.restore_media_mismatch");
                if (!track->version_)
                    track->version_ = frozen->version_;
                stream = std::move(frozen->stream_);
            }
            track->stream_ = std::move(*stream);
            return {};
        },
        [this, track, context, resumeSaved](domain::OperationId, app::Status status) noexcept {
            if (auto revision{std::exchange(track->resolvedRevision_, std::nullopt)})
                track->queueRevision_ = queue_ && queue_->current_ == track->item_ ? queue_->revision_ : *revision;
            if (!status || closing_ || track->attempt_.cancellation_.is_cancelled())
            {
                finish(*track, std::move(status));
                return;
            }
            try
            {
                if (resumeSaved || track->targetMs_)
                {
                    const auto resolved{player_.handle(app::SourceResolved{track->attempt_, track->source()})};
                    if (!resolved)
                    {
                        finish(*track, std::unexpected(resolved.error().error_));
                        return;
                    }
                    if (resolved->state_ == app::PlaybackState::Failed)
                    {
                        finish(*track, {});
                        return;
                    }
                }
                if (resumeSaved)
                {
                    /* en: Only Core can turn a saved position into a seek on these sealed bytes.
                     * zh_CN: 仅 Core 能为这些封印字节把已保存位置转换为定位请求。 */
                    const auto target{player_.restore_seek_target(track->attempt_)};
                    if (!target)
                    {
                        finish(*track,
                               failure(domain::ErrorCode::ResolveFailed, "local_playback.saved_seek_unavailable"));
                        return;
                    }
                    track->targetMs_       = target->positionMs_;
                    track->restoreRequest_ = target->request_;
                }
                static_cast<void>(player_.handle(app::BufferingStarted{track->attempt_}));
                /* en: Move the verified stream to Audio; decoding and PCM delivery never wait for Database.
                 * zh_CN: 将已核验的流移交 Audio，解码和 PCM 提交不等待 Database。 */
                auto queued{root_.post_audio(
                    context,
                    [track, stream = std::move(track->stream_)](
                        audio::IAudioOutput& output, audio::PcmFormat format, const domain::OperationContext& current,
                        std::stop_token stop) { return play_track(*track, *stream, output, format, current, stop); },
                    [this, track](domain::OperationId, app::Status result) noexcept {
                        if (fixedOutput_ && !result &&
                            result.error().code_ == domain::ErrorCode::AudioDeviceUnavailable)
                        {
                            /* en: A lost sink may also reject stop. A stop failure alone remains terminal.
                             * zh_CN: 断开的设备也可能拒绝停止。仅停止失败时仍保留终止错误。 */
                            if (track->interrupted_)
                                track->stopError_.reset();
                            track->interrupted_ = !track->stopError_;
                        }
                        finish(*track, std::move(result));
                    })};
                if (!queued)
                {
                    finish(*track, std::move(queued));
                }
            }
            catch (...)
            {
                finish(*track, failure(domain::ErrorCode::Internal, "local_playback.audio_dispatch_failed"));
            }
        })};
    if (!admitted)
    {
        finish(*track, std::unexpected(admitted.error()));
        return admitted;
    }
    track_ = std::move(track);
    return {};
}

void LocalPlaybackSession::Impl::complete_track(const std::shared_ptr<Track>& completed)
{
    /* en: Exact EOF without PCM, and successful tails with precise device consumption, may confirm an end.
     * Qt callback consumption is estimated and must not replace a hardware drain acknowledgment.
     * zh_CN: 无首帧的精确曲尾和具有精确设备消费证据的尾部可以确认曲终。Qt 回调消费只是估计，不能替代硬件排空回执。 */
    const auto&                       track{*completed};
    std::optional<app::PlaybackDrain> drain;
    if (track.targetMs_ == track.durationMs_.load() && !track.checkpoint_)
    {
        const auto source{track.source()};
        drain = app::DrainedSeekEnd{source.id_, *track.targetMs_, track.durationMs_.load(),
                                    {},         source.edition_,  track.restoreRequest_};
    }
    else if (track.checkpoint_)
    {
        const auto& [start, clock]{*track.checkpoint_};
        const auto started{player_.handle(start)};
        if (!started)
        {
            static_cast<void>(player_.handle(app::PlaybackStopped{track.attempt_}));
            return;
        }
        if (started->state_ == app::PlaybackState::Failed)
            return;
        if (track.preciseDrain_)
            drain.emplace(app::DrainedOutput{clock, std::nullopt, start.reference()});
        else if (track.can_checkpoint() && accept_checkpoint_clock(track, clock))
        {
            const auto playback{app::PlaybackCheckpoint::capture(player_)};
            if (playback.position_)
                save_terminal_checkpoint(playback, *track.queueRevision_);
        }
    }
    if (drain)
    {
        if (track.control_ == Control::Resumed && player_.snapshot().intent_ == app::PlaybackIntent::Pause)
            static_cast<void>(player_.handle(app::ResumeCommand{}));
        const auto ended{player_.handle(app::PlaybackEnded{track.attempt_, std::move(*drain)})};
        if (!ended)
        {
            static_cast<void>(player_.handle(app::PlaybackStopped{track.attempt_}));
            return;
        }
        if (!track.checkpoint_ && ended->state_ != app::PlaybackState::Failed)
            observe_seek(track);
        if (track.can_checkpoint() && (ended->state_ == app::PlaybackState::Stopped ||
                                       ended->state_ == app::PlaybackState::Ended || ended->atConfirmedEnd_))
            save_terminal_checkpoint(app::PlaybackCheckpoint::capture(player_), *track.queueRevision_);
        if (ended->atConfirmedEnd_ && !closing_)
            releasedTrack_ = completed;
    }
    else
    {
        /* en: Decoder EOF plus a settled padded tail permits a handoff on the estimating Qt backend,
         * but does not prove hardware drain or justify clearing a checkpoint on its own.
         * zh_CN: 解码结束且补静音的尾部收尾完成后，估算型 Qt 后端可交接下一项，但不能据此确认硬件排空或清除检查点。 */
        const bool naturalTail{!closing_ && track.checkpoint_ && queue_ && queue_->current_ == track.item_};
        static_cast<void>(player_.handle(app::PlaybackStopped{track.attempt_, naturalTail}));
    }
    const auto snapshot{player_.snapshot()};
    if (!closing_ && snapshot.state_ == app::PlaybackState::Stopped && !snapshot.canGoNext_ && queue_ &&
        queue_->current_ == track.item_ &&
        (queue_->options_.shuffle_
             ? std::ranges::max_element(queue_->items_, {}, &data::LocalQueueItem::shuffleRank_)->id_
             : queue_->items_.back().id_) != track.item_)
        queueError_ = failure(domain::ErrorCode::ResolveFailed, "queue.noPlayableSuccessor").error();
    finished_ = true;
}

void LocalPlaybackSession::Impl::finish(Track& track, app::Status result) noexcept
{
    if (track_.get() == &track && !track.attempt_.cancellation_.is_cancelled())
    {
        if (!closing_ && track.checkpoint_ && ((result && track.newItem_) || track.queueRevision_))
            publish_start();
        if (track.savingItem_)
        {
            track.deferredAudio_.emplace(std::move(result));
            return;
        }
        if (track.itemSaveError_)
            result = std::unexpected{std::move(*track.itemSaveError_)};
    }
    auto selected{std::move(track_)};
    auto selection{std::exchange(pendingFile_, std::nullopt)};
    /* en: Quiesce may deliver the loss before the next poll. Settle only the current output;
     * a retry without a new clock may retain its offset but must not replace the final save on shutdown.
     * zh_CN: 关停可能先于下次轮询交付设备中断。仅结算当前输出；重试未取得新时钟时可保留原位置，
     * 但关停时不得覆盖最终断点。 */
    const bool currentOutput{selected.get() == &track && !selection && !pendingSeek_ && !pendingQueued_ &&
                             !track.attempt_.cancellation_.is_cancelled()};
    const bool deviceLost{!result && fixedOutput_ && track.interrupted_ && !track.itemSaveError_ && !track.stopError_};
    if (currentOutput && deviceLost && (track.checkpoint_ || !closing_))
    {
        const auto paused{
            player_.handle(app::PlaybackPaused{track.attempt_,
                                               std::nullopt,
                                               {app::ReleasedOutput{track.checkpoint_},
                                                app::DeviceInterruption{1, player_.snapshot().resumeEpoch_}}}
            )
        };
        if (paused && paused->state_ == app::PlaybackState::Paused && !paused->session_)
        {
            if (!closing_)
                releasedTrack_ = selected;
            if (track.can_checkpoint())
                save_terminal_checkpoint(app::PlaybackCheckpoint::capture(player_), *track.queueRevision_);
            return;
        }
    }
    if (closing_)
    {
        if (!selection && !pendingSeek_ && !track.stopError_ && track.can_checkpoint() &&
            !track.attempt_.cancellation_.is_cancelled() && result)
            complete_track(selected);
        /* en: Quiesce delivers the stopped audio task before final capture. Reconcile its physical clock on
         * Core; an unlanded seek, superseded attempt or decode failure must not overwrite a saved position.
         * zh_CN: 关停在最终采集前交付已停止的音频任务。由 Core 核验物理时钟；未落地定位、旧代次或解码失败
         * 均不得覆盖已保存的位置。 */
        if (!selection && !pendingSeek_ && !track.stopError_ && track.can_checkpoint() && track.checkpoint_ &&
            !track.attempt_.cancellation_.is_cancelled() && !result &&
            result.error().code_ == domain::ErrorCode::Cancelled)
        {
            const app::PlaybackFailure cancelled{.error_ = std::move(result.error()), .checkpoint_ = track.checkpoint_};
            const auto                 settled{player_.handle(app::PlaybackFailed{track.attempt_, cancelled})};
            if (settled && settled->state_ == app::PlaybackState::Failed && settled->error_ &&
                settled->error_->code_ == domain::ErrorCode::Cancelled)
                services_.stage_final_playback(app::PlaybackCheckpoint::capture(player_), *track.queueRevision_);
        }
        return;
    }
    stopError_ = track.stopError_;
    if (selection)
    {
        /* en: Only a physical stop failure belongs to the shared output. Never publish A's result or
         * checkpoint for B; a stop during handoff has already cancelled B as well.
         * zh_CN: 只有物理停止失败影响共用设备。不能把 A 的结果或检查点用于 B；交接中停止也会取消 B。
         */
        if (!stopError_ && !selected->attempt_.cancellation_.is_cancelled())
        {
            try
            {
                static_cast<void>(submit(selected, std::move(selection)));
            }
            catch (...)
            {
                static_cast<void>(player_.handle(app::PlaybackFailed{
                    selected->attempt_,
                    {.error_ = failure(domain::ErrorCode::Internal, "local_playback.selection_failed").error()}}));
            }
        }
        return;
    }
    if (auto target{std::exchange(pendingSeek_, std::nullopt)}; target && !stopError_)
    {
        try
        {
            static_cast<void>(restart_track(selected, *target));
        }
        catch (...)
        {
            static_cast<void>(player_.handle(app::PlaybackFailed{
                player_.event_context(),
                {.error_ = failure(domain::ErrorCode::Internal, "local_playback.seek_failed").error()}}));
        }
        return;
    }
    if (pendingQueued_)
    {
        try
        {
            launch_pending_queued();
        }
        catch (...)
        {
            static_cast<void>(player_.handle(app::PlaybackFailed{
                player_.event_context(),
                {.error_ = failure(domain::ErrorCode::Internal, "local_playback.selection_failed").error()}}));
        }
        return;
    }
    if (track.attempt_.cancellation_.is_cancelled())
    {
        /* en: Stop already invalidated this attempt; completion only settles the physical output.
 * zh_CN: 停止命令已使本代失效；完成回执只确认底层输出收尾。
 */
        return;
    }
    if (result)
        complete_track(selected);
    else
    {
        static_cast<void>(player_.handle(app::PlaybackFailed{
            track.attempt_, {.error_ = std::move(result.error()), .checkpoint_ = track.checkpoint_}
        }));
    }
}

} /* namespace tone_ferry::platform::arch */
