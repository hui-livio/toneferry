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
app::Status LocalPlaybackSession::Impl::open_file(std::filesystem::path path, std::string displayName,
                                                  LocalFileLifetime                    lifetime,
                                                  std::optional<std::filesystem::path> lyrics,
                                                  std::vector<std::filesystem::path>   following)
{
    if (!following.empty() && (!queue_ || lifetime != LocalFileLifetime::UserSelection))
        return failure(domain::ErrorCode::InvalidArgument, "queue.invalidBatch");
    if (closing_ || !root_.accepts_commands())
    {
        return failure(domain::ErrorCode::InvalidState, "local_playback.closed");
    }
    if (queueEditPending_)
        return failure(domain::ErrorCode::Busy, "queue.pending");
    if (local_source_state() != app::PluginViewState::Enabled)
    {
        return failure(domain::ErrorCode::ProviderUnavailable, "local_playback.provider_unavailable");
    }
    if (track_ && player_.snapshot().state_ == app::PlaybackState::Stopped)
    {
        return failure(domain::ErrorCode::Busy, "local_playback.busy");
    }
    if (stopError_)
    {
        return failure(*stopError_, "local_playback.audio_closed");
    }
    try
    {
        /* en: Freeze the outgoing binding before Load invalidates its generation; the new item gets no old
         * offset. An armed interval also proves the old queue revision has been published to the owner.
         * zh_CN: 在 Load 使旧代次失效前冻结旧绑定，新项不继承偏移；拥有者启动保存周期后才读取已发布的旧修订号。 */
        if (track_ && track_->nextWrite_ != domain::SteadyTimePoint::max() && track_->queueRevision_ &&
            accept_checkpoint_clock(*track_, take_clock_sample(*track_)))
        {
            const auto outgoing{app::PlaybackCheckpoint::capture(player_)};
            save_terminal_checkpoint(outgoing, *track_->queueRevision_);
        }
        const data::LocalQueueItem item{domain::QueueItemId{domain::Uuid::random_v4()},
                                        domain::TrackId{domain::Uuid::random_v4()}};
        const auto                 loaded{
            player_.handle(
                app::LoadCommand{.item_ = {.queueItem_ = item.id_, .track_ = item.track_, .durationMs_ = std::nullopt},
                                 .playImmediately_ = true}
                )
        };
        if (!loaded)
        {
            return std::unexpected(loaded.error().error_);
        }
        releasedTrack_.reset();
        pendingQueued_.reset();
        auto track{std::make_shared<Track>(player_.event_context(), services_.make_track_host(lifetime), item.id_)};
        if (queue_ && lifetime == LocalFileLifetime::UserSelection)
            track->newItem_.emplace(item, queue_->revision_);
        track->followingFiles_ = std::move(following);
        /* en: shortcut: cap the track, including subsequent seeks, at one hour until I/O has separate deadlines.
         * zh_CN: 整轨及后续定位共用一小时上限，待读写具备独立截止后移除。
         */
        track->attempt_.deadline_ = domain::SteadyTimePoint::clock::now() + 1h;
        plugin::LocalFileSelection selection{std::move(path), std::move(displayName),
                                             lifetime == LocalFileLifetime::UserSelection ? std::move(lyrics)
                                                                                          : std::nullopt};
        if (track_)
        {
            /* en: Load cancelled the outgoing attempt. Publish the new track to controls now, but only
             * its predecessor's completion may hand over the device. Keep just the latest selection.
             * zh_CN: Load 已取消旧操作。控制命令立即指向新曲目，但设备须在旧任务完成后交接，只保留最后一次选择。
             */
            pendingSeek_.reset();
            pendingFile_ = std::move(selection);
            track_       = std::move(track);
            return {};
        }
        return submit(track, std::move(selection));
    }
    catch (...)
    {
        pendingSeek_.reset();
        if (player_.snapshot().session_)
        {
            static_cast<void>(player_.handle(app::StopCommand{}));
        }
        return failure(domain::ErrorCode::Internal, "local_playback.selection_failed");
    }
}

app::Status LocalPlaybackSession::Impl::queue_file(std::filesystem::path path, std::string displayName,
                                                   app::QueueInsertion                  insertion,
                                                   std::optional<std::filesystem::path> lyrics)
{
    if (auto ready{queue_ready()}; !ready)
        return ready;
    if (insertion != app::QueueInsertion::Next && insertion != app::QueueInsertion::Append)
        return failure(domain::ErrorCode::InvalidArgument, "queue.invalidInsertMode");
    const auto mode{insertion == app::QueueInsertion::Next ? data::LocalQueueInsertMode::Next
                                                           : data::LocalQueueInsertMode::Append};
    auto       context{operation(domain::SteadyTimePoint::clock::now() + 5s)};
    context.provider_ = services_.local_provider_id();

    struct Imported
    {
        domain::LocalAssetId     asset_;
        data::LocalTrackMetadata metadata_;
    };

    auto       prepared{std::make_shared<std::optional<Imported>>()};
    const auto expected{queue_->revision_};
    auto       posted{root_.post(
        app::WorkerDomain::Plugin, context,
        [this, prepared,
         selection = plugin::LocalFileSelection{std::move(path), std::move(displayName), std::move(lyrics)}](
            const domain::OperationContext& current, std::stop_token stop) -> app::Status {
            const std::stop_callback cancel{stop, [&current] { current.cancellation_.cancel(); }};
            auto selectedProvider{services_.local_provider_for(current, plugin::ProviderCapability::ImportLocal)};
            if (!selectedProvider)
                return std::unexpected{std::move(selectedProvider.error())};
            auto host{services_.make_track_host(LocalFileLifetime::UserSelection)};
            auto grant{host->authorize(selection, current)};
            if (!grant)
                return std::unexpected{std::move(grant.error())};
            auto imported{selectedProvider->session_.import_local(*host, grant->assetRef_, current)};
            if (!imported)
            {
                services_.discard_failed_provider(imported.error().code_);
                return std::unexpected{std::move(imported.error())};
            }
            auto metadata{import_metadata(*host, grant->assetRef_, current)};
            if (!metadata)
                return std::unexpected(std::move(metadata.error()));
            prepared->emplace(grant->asset_, std::move(*metadata));
            return {};
        },
        [this, prepared, expected, mode](domain::OperationId, app::Status status) noexcept {
            queueEditPending_ = false;
            if (!status)
                queueError_ = std::move(status.error());
            if (!status || closing_)
                return;
            try
            {
                auto context{operation(domain::SteadyTimePoint::clock::now() + 5s)};
                context.provider_ = services_.local_provider_id();
                const data::LocalQueueItem item{domain::QueueItemId{domain::Uuid::random_v4()},
                                                domain::TrackId{domain::Uuid::random_v4()}};
                auto                       inserted{write_queue(
                    context,
                    [this, item, prepared, expected, mode](const domain::OperationContext& request) {
                        const auto& imported{**prepared};
                        return services_.insert_selection(item, imported.asset_,
                                                          domain::SourceId{imported.asset_.value()}, expected, request,
                                                          mode, {}, std::span{&imported.metadata_, 1U});
                    },
                    [](const data::LocalQueueSnapshot&) {})};
                if (!inserted)
                    queueError_ = std::move(inserted.error());
            }
            catch (...)
            {
                queueError_ = failure(domain::ErrorCode::Internal, "queue.write").error();
            }
        })};
    queueEditPending_ = posted.has_value();
    return posted;
}

std::vector<LocalQueueRowView> LocalPlaybackSession::Impl::queue() const
{
    std::vector<LocalQueueRowView> rows;
    if (queue_)
    {
        rows.reserve(queue_->items_.size());
        for (const auto& item : queue_->items_)
            rows.push_back({item.id_, item.title_, item.id_ == queue_->current_, item.unavailable_});
    }
    return rows;
}

app::Status LocalPlaybackSession::Impl::next()
{
    if (auto ready{queue_ready()}; !ready)
        return ready;
    const auto item{player_.navigation_target()};
    return item ? select_queued(*item) : failure(domain::ErrorCode::InvalidState, "queue.noNext");
}

app::Status LocalPlaybackSession::Impl::previous()
{
    if (auto ready{queue_ready()}; !ready)
        return ready;
    if (track_ && !track_->attempt_.cancellation_.is_cancelled())
        static_cast<void>(accept_checkpoint_clock(*track_, take_clock_sample(*track_)));
    const auto before{player_.snapshot()};
    const auto target{player_.navigation_target(true)};
    if (!target)
        return failure(domain::ErrorCode::InvalidState, "queue.noPrevious");
    if (target != before.currentItem_)
        return select_queued(*target);
    if (before.canSeek_ && (track_ || releasedTrack_))
        return seek(0U);
    const auto* item{find_queue_item(target)};
    if (!item)
        return failure(domain::ErrorCode::InvalidState, "queue.itemNotFound");
    return apply_queued_selection(*item, false);
}

app::Status LocalPlaybackSession::Impl::play_queued(domain::QueueItemId item)
{
    if (auto ready{queue_ready()}; !ready)
        return ready;
    return select_queued(item, true);
}

app::Status LocalPlaybackSession::Impl::clear_queue(domain::AggregateRevision revision)
{
    if (auto ready{queue_ready()}; !ready)
        return ready;
    if (queue_->revision_ != revision)
        return failure(domain::ErrorCode::Conflict, "queue.conflictRefreshed");
    return write_queue(
        operation(domain::SteadyTimePoint::clock::now() + 5s),
        [this, revision](const domain::OperationContext& request) {
            return services_.database().clear_local_queue(revision, request.deadline_, request.cancellation_.observe());
        },
        [this](const data::LocalQueueSnapshot&) {
            /* en: Cancel only after commit. Clearing in one step avoids opening intermediate successors.
             * zh_CN: 仅在提交后取消播放，一次清空避免依次启动中间后继项。 */
            player_.clear_queue();
            handoff_queued();
        });
}

app::Status LocalPlaybackSession::Impl::remove_queued(domain::QueueItemId id)
{
    if (auto ready{queue_ready()}; !ready)
        return ready;
    if (!find_queue_item(id))
        return failure(domain::ErrorCode::InvalidArgument, "queue.itemNotFound");
    const auto target{player_.current_after_remove(id, queue_->current_)};
    return edit_selection(target, id, [this, id](const data::LocalQueueSnapshot& committed) {
        if (closing_)
            return;
        const bool wasCurrent{player_.snapshot().currentItem_ == id};
        auto       erased{player_.handle(app::RemoveQueueItemCommand{id})};
        if (!erased)
            recover_selection(committed, std::move(erased.error().error_));
        else if (wasCurrent)
            handoff_queued();
    });
}

app::Status LocalPlaybackSession::Impl::favorite_command(domain::TrackId track, bool play,
                                                         std::optional<plugin::LocalFileSelection> replacement)
{
    if (auto ready = queue_ready(); !ready)
        return ready;
    auto context      = operation(domain::SteadyTimePoint::clock::now() + 5s);
    context.provider_ = services_.local_provider_id();

    struct Prepared
    {
        std::optional<domain::LocalAssetId> asset_;
        std::optional<domain::SourceId>     source_;
    };

    auto       prepared   = std::make_shared<Prepared>();
    const auto expected   = queue_->revision_;
    const auto generation = player_.snapshot().generation_;
    const auto epoch      = sourceEpoch_;
    const bool reselect   = replacement.has_value();
    auto       posted     = root_.post(
        app::WorkerDomain::Plugin, context,
        [this, prepared, track, replacement = std::move(replacement)](const domain::OperationContext& request,
                                                                      std::stop_token stop) -> app::Status {
            const std::stop_callback cancel{stop, [&request] { request.cancellation_.cancel(); }};
            auto selectedProvider{services_.local_provider_for(request, plugin::ProviderCapability::ImportLocal)};
            if (!selectedProvider)
                return std::unexpected{std::move(selectedProvider.error())};
            auto host  = services_.make_track_host(LocalFileLifetime::UserSelection);
            auto grant = [&]() -> domain::Result<plugin::AssetRef> {
                if (replacement)
                {
                    auto authorized = host->authorize(*replacement, request);
                    if (!authorized)
                        return std::unexpected{authorized.error()};
                    prepared->asset_  = authorized->asset_;
                    prepared->source_ = domain::SourceId{authorized->asset_.value()};
                    return std::move(authorized->assetRef_);
                }
                auto selected = services_.favorite_source(track, *request.provider_, request);
                if (!selected)
                    return std::unexpected{selected.error()};
                const auto asset = domain::Uuid::parse(selected->stableId_);
                if (!asset || asset->to_string() != selected->stableId_)
                    return std::unexpected{
                        failure(domain::ErrorCode::NotFound, "library.favoriteSourceMissing").error()};
                prepared->asset_  = domain::LocalAssetId{*asset};
                prepared->source_ = selected->source_;
                return host->reissue_asset_ref(*prepared->asset_, request);
            }();
            if (!grant)
                return std::unexpected{grant.error()};
            auto imported = selectedProvider->session_.import_local(*host, *grant, request);
            if (!imported)
            {
                services_.discard_failed_provider(imported.error().code_);
                return std::unexpected{std::move(imported.error())};
            }
            return {};
        },
        [this, prepared, track, play, reselect, expected, generation, epoch](domain::OperationId,
                                                                             app::Status result) noexcept {
            queueEditPending_ = false;
            if (!result)
            {
                queueError_ = std::move(result.error());
                if (!reselect && (queueError_->messageKey_ == "local_media.file_missing" ||
                                  queueError_->messageKey_ == "local_media.file_identity_changed" ||
                                  queueError_->messageKey_ == "local_media.asset_not_active" ||
                                  queueError_->messageKey_ == "local_media.asset_not_found"))
                    queueError_->messageKey_ = "library.favoriteSourceMissing";
                return;
            }
            if (closing_ || epoch != sourceEpoch_)
                return;
            try
            {
                const auto item    = data::LocalQueueItem{domain::QueueItemId{domain::Uuid::random_v4()}, track};
                auto       request = operation(domain::SteadyTimePoint::clock::now() + 5s);
                request.provider_  = services_.local_provider_id();
                auto inserted      = write_queue(
                    request,
                    [this, prepared, item, reselect, play, expected](const domain::OperationContext& current) {
                        if (reselect)
                            return services_.database().reselect_local_favorite(item.track_, *prepared->asset_,
                                                                                *current.provider_, expected, current);
                        return services_.database().insert_local_playback(
                            item, *prepared->asset_, *prepared->source_, *current.provider_, expected,
                            current.deadline_, current.cancellation_.observe(),
                            play ? data::LocalQueueInsertMode::PlayFavorite
                                 : data::LocalQueueInsertMode::AppendFavorite);
                    },
                    [this, item, play, reselect, generation, epoch](const data::LocalQueueSnapshot& committed) {
                        if (play && !reselect)
                            play_inserted(committed, item.id_, generation, epoch);
                    });
                if (!inserted)
                    queueError_ = std::move(inserted.error());
            }
            catch (...)
            {
                queueError_ = failure(domain::ErrorCode::Internal, "library.favoriteCommand").error();
            }
        });
    queueEditPending_ = posted.has_value();
    return posted;
}

void LocalPlaybackSession::Impl::play_inserted(const data::LocalQueueSnapshot& committed, domain::QueueItemId item,
                                               domain::PlaybackGeneration generation, std::uint64_t epoch)
{
    if (closing_)
        return;
    /* en: A stop or provider transition after submission must not start the newly committed row.
     * zh_CN: 提交后若停止或切换音源，不得起播新提交的行。 */
    const auto now = player_.snapshot();
    const bool stopped =
        now.state_ == app::PlaybackState::Stopped && now.userInitiated_ && now.generation_ != generation;
    const bool allow =
        epoch == sourceEpoch_ && local_source_state() == app::PluginViewState::Enabled && !stopError_ && !stopped;
    const auto row{std::ranges::find(committed.items_, item, &data::LocalQueueItem::id_)};
    if (row == committed.items_.end())
        return;
    auto loaded{player_.handle(app::LoadCommand{playback_item(*row), allow})};
    if (!loaded)
        recover_selection(committed, loaded.error().error_);
    else
        handoff_queued(&*row);
}

app::Status LocalPlaybackSession::Impl::update_options(domain::PlaybackOptionsPatch patch)
{
    if (auto ready = queue_ready(); !ready)
        return ready;
    if (auto checked = domain::apply_playback_options(queue_.value().options_, patch); !checked)
        return std::unexpected{checked.error()};
    return write_queue(
        operation(domain::SteadyTimePoint::clock::now() + 5s),
        [this, patch, expected = queue_.value().revision_](const domain::OperationContext& request) {
            return services_.database().update_local_playback_options(patch, expected, request.deadline_,
                                                                      request.cancellation_.observe());
        },
        [](const data::LocalQueueSnapshot&) {}, true);
}

app::PlaybackItem LocalPlaybackSession::Impl::playback_item(const data::LocalQueueItem& item)
{
    return {.queueItem_ = item.id_, .track_ = item.track_, .durationMs_ = std::nullopt};
}

std::optional<LocalLyricsSelection>
LocalPlaybackSession::Impl::lyrics_selection(std::optional<domain::QueueItemId> item) const noexcept
{
    const auto* saved{find_queue_item(item)};
    if (!saved || !saved->selection_ || saved->unavailable_)
        return std::nullopt;
    return LocalLyricsSelection{saved->id_, saved->track_, saved->selection_->source_};
}

const data::LocalQueueItem*
LocalPlaybackSession::Impl::find_queue_item(std::optional<domain::QueueItemId> id) const noexcept
{
    if (!queue_ || !id)
        return nullptr;
    const auto row{std::ranges::find(queue_->items_, *id, &data::LocalQueueItem::id_)};
    return row == queue_->items_.end() ? nullptr : &*row;
}

void LocalPlaybackSession::Impl::commit_queue(data::LocalQueueSnapshot snapshot)
{
    auto entries{snapshot.items_ | std::views::transform([](const data::LocalQueueItem& item) {
                     return app::PlaybackQueueEntry{playback_item(item), item.unavailable_, item.shuffleRank_};
                 }) |
                 std::ranges::to<std::vector>()};
    /* en: Non-selection edits keep a checkpoint on the same item but advance its write guard.
     * zh_CN: 非选曲编辑不改变同项检查点，但须更新其写入修订号。 */
    for (const auto& track : {track_, releasedTrack_})
        if (track && track->queueRevision_ && track->queueRevision_ != snapshot.revision_ &&
            track->item_ == snapshot.current_)
        {
            track->queueRevision_ = snapshot.revision_;
            track->lastQueuedPosition_.reset();
        }
    services_.update_final_queue(snapshot);
    player_.set_queue(std::move(entries), snapshot.options_);
    if (track_)
        track_->requestedGain_ = snapshot.options_.muted_ ? 0.0F : snapshot.options_.volume_;
    queue_ = std::move(snapshot);
}

app::Status LocalPlaybackSession::Impl::queue_ready() const
{
    if (closing_ || !root_.accepts_commands() || !queue_ || stopError_)
        return failure(domain::ErrorCode::InvalidState, "queue.unavailable");
    if (local_source_state() != app::PluginViewState::Enabled)
        return failure(domain::ErrorCode::ProviderUnavailable, "local_playback.provider_unavailable");
    if (queue_busy())
        return failure(domain::ErrorCode::Busy, "queue.pending");
    return {};
}

bool LocalPlaybackSession::Impl::queue_busy() const noexcept
{
    return queueEditPending_ || pendingFile_ || pendingQueued_ || pendingSeek_ ||
           (track_ && (track_->newItem_ || track_->savingItem_));
}

bool LocalPlaybackSession::Impl::can_refresh_queue(const data::LocalQueueSnapshot& fresh) const
{
    /* en: Refresh order on conflict, but never replace a live selection whose identity changed externally.
     * zh_CN: 冲突时刷新顺序，但不能替换被外部改写身份的活动选曲。 */
    if (fresh.current_ != queue_->current_)
        return false;
    const auto* before{find_queue_item(fresh.current_)};
    const auto  after{std::ranges::find(fresh.items_, fresh.current_, &data::LocalQueueItem::id_)};
    return !before || (after != fresh.items_.end() && *before == *after && before->selection_ == after->selection_);
}

app::Status LocalPlaybackSession::Impl::select_queued(domain::QueueItemId id, bool play)
{
    const auto* item{find_queue_item(id)};
    if (!item)
        return failure(domain::ErrorCode::InvalidArgument, "queue.itemNotFound");
    const auto generation{player_.snapshot().generation_};
    return edit_selection(
        id, std::nullopt,
        [this, id, play, generation, sourceEpoch = sourceEpoch_](const data::LocalQueueSnapshot& committed) {
            if (closing_)
                return;
            const auto now{player_.snapshot()};
            const bool stopped{now.state_ == app::PlaybackState::Stopped && now.userInitiated_ &&
                               now.generation_ != generation};
            const bool allowPlay{sourceEpoch_ == sourceEpoch && local_source_state() == app::PluginViewState::Enabled &&
                                 !stopError_};
            auto       selected{player_.select_queued_item(id, play && !stopped && allowPlay)};
            if (!selected)
                recover_selection(committed, std::move(selected.error().error_));
            else
                handoff_queued();
        });
}

app::Status LocalPlaybackSession::Impl::apply_queued_selection(const data::LocalQueueItem& item, bool play)
{
    auto selected{player_.select_queued_item(item.id_, play)};
    if (!selected)
        return std::unexpected{std::move(selected.error().error_)};
    handoff_queued();
    launch_pending_queued();
    return {};
}

void LocalPlaybackSession::Impl::recover_selection(const data::LocalQueueSnapshot& committed,
                                                   domain::ServiceError            error)
{
    /* en: The database has already committed. Drop the old attempt and load the committed row stopped,
     * without generating IDs. The caller installs the full queue after this callback.
     * zh_CN: 数据库已经提交。取消旧尝试，不生成标识，以停止态载入已提交的选中项。
     * 调用方在回调结束后安装完整队列。 */
    const auto row = std::ranges::find(committed.items_, committed.current_, &data::LocalQueueItem::id_);
    if (row == committed.items_.end() || !player_.handle(app::LoadCommand{playback_item(*row), false}))
        player_.clear_queue();
    handoff_queued();
    queueError_ = std::move(error);
}

void LocalPlaybackSession::Impl::handoff_queued(const data::LocalQueueItem* committedItem)
{
    releasedTrack_.reset();
    pendingSeek_.reset();
    pendingQueued_.reset();
    finished_ = false;
    const auto snapshot{player_.snapshot()};
    if (!snapshot.session_ || snapshot.state_ != app::PlaybackState::Resolving)
        return;
    /* en: A late database receipt can select a row, but cannot reopen a disabled provider or a failed output.
     * zh_CN: 迟到的数据库回执可以选中条目，但不能重新开启已停用的音源或已故障的输出。 */
    if (local_source_state() != app::PluginViewState::Enabled || stopError_)
        static_cast<void>(player_.handle(app::StopCommand{}));
    else if (const auto* item{committedItem ? committedItem : find_queue_item(snapshot.currentItem_)})
        pendingQueued_ = *item;
}

void LocalPlaybackSession::Impl::launch_pending_queued()
{
    if (track_ || !pendingQueued_)
        return;
    const auto item{std::exchange(pendingQueued_, std::nullopt)};
    if (local_source_state() != app::PluginViewState::Enabled || stopError_)
        static_cast<void>(player_.handle(app::StopCommand{}));
    else
        static_cast<void>(start_queued(*item));
}

app::Status LocalPlaybackSession::Impl::start_queued(const data::LocalQueueItem& item, bool resumeSaved,
                                                     bool sealFromStart)
{
    return submit(std::make_shared<Track>(player_.event_context(),
                                          services_.make_track_host(LocalFileLifetime::UserSelection), item.id_),
                  std::nullopt, item, resumeSaved, sealFromStart);
}

} /* namespace tone_ferry::platform::arch */
