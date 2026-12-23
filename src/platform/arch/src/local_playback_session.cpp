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
LocalPlaybackSession::Impl::Impl(std::unique_ptr<LocalServices> services, std::unique_ptr<audio::IAudioOutput> output)
    : services_{*services}, root_{std::move(services), std::move(output)}
{
    services_.attach_storage(root_);
}

app::Status LocalPlaybackSession::Impl::start(audio::DeviceSelection selection)
{
    const bool fixed{selection.mode_ == audio::DeviceRouteMode::Fixed};
    auto       started{root_.start({.sampleRate_ = 48000}, std::move(selection))};
    fixedOutput_ = fixed || services_.fixedRoute_;
    if (!started)
        return started;
    if (auto queue{services_.take_startup_queue()})
    {
        commit_queue(std::move(*queue));
        if (const auto* item{find_queue_item(queue_->current_)})
        {
            /* en: Startup installs only a position hint; authorization is checked on the first explicit play.
             * zh_CN: 启动只装入位置提示，首次显式播放时再验权。 */
            const auto checkpoint{queue_->checkpoint_.transform([item](const data::LocalQueueCheckpoint& saved) {
                return app::SavedPlaybackPosition{item->id_, item->track_, saved.source_, saved.edition_,
                                                  saved.positionMs_};
            })};
            if (auto restored{player_.handle(app::RestoreItemCommand{playback_item(*item), checkpoint})}; !restored)
            {
                static_cast<void>(shutdown());
                return std::unexpected{std::move(restored.error().error_)};
            }
        }
    }
    workerState_ = services_.starts_disabled() ? app::PluginViewState::Disabled : app::PluginViewState::Enabled;
    scale_       = services_.startup_scale();
    return {};
}

app::Status LocalPlaybackSession::Impl::shutdown()
{
    closing_ = true;
    auto result{root_.shutdown()};
    /* en: A reentrant shutdown is rejected before admission closes; keep the running session usable.
       zh_CN: 重入关停会在关闭准入前被拒绝，仍在运行的会话必须保持可用。 */
    if (root_.accepts_commands())
        closing_ = false;
    return result && closingDisposeError_ ? std::unexpected(*closingDisposeError_) : result;
}

LocalPlaybackSnapshot LocalPlaybackSession::Impl::poll()
{
    /* en: Shutdown drains and releases the track without publishing another player event.
     * zh_CN: 关停会收尾并释放曲目，此后不再发布播放器事件。
     */
    if (closing_)
    {
        return {.state_ = LocalPlaybackState::OutputClosed, .error_ = stopError_};
    }
    while (root_.deliver_one())
    {
    }
    if (track_ && !track_->attempt_.cancellation_.is_cancelled())
        publish_start();
    if (!track_ && !queueEditPending_ && !stopError_ && player_.snapshot().state_ == app::PlaybackState::Ended)
    {
        if (const auto item{player_.natural_target()})
        {
            if (auto advanced{select_queued(*item, true)}; !advanced)
            {
                queueError_ = std::move(advanced.error());
                static_cast<void>(player_.handle(app::StopCommand{}));
            }
        }
        else
            static_cast<void>(player_.handle(app::StopCommand{}));
    }
    auto       view{playback_view()};
    const auto snapshot{player_.snapshot()};
    const bool canEdit{queue_ && !stopError_ && local_source_state() == app::PluginViewState::Enabled && !queue_busy()};
    if (queue_)
        view.options_ = queue_->options_;
    view.queue_           = {.revision_     = queue_ ? std::optional{queue_->revision_} : std::nullopt,
                             .playbackItem_ = snapshot.currentItem_,
                             .editable_     = canEdit,
                             .pending_      = queueEditPending_,
                             .canNext_      = canEdit && snapshot.canGoNext_,
                             .canPrevious_  = canEdit && snapshot.canGoPrevious_,
                             .canPlay_      = canEdit && (snapshot.state_ == app::PlaybackState::Idle
                                                              ? snapshot.canGoNext_
                                                              : find_queue_item(snapshot.currentItem_) != nullptr),
                             .canStop_      = snapshot.currentItem_.has_value() && !stopError_ &&
                                              snapshot.state_ != app::PlaybackState::Stopped,
                             .error_        = std::exchange(queueError_, std::nullopt)};
    view.lyricsSelection_ = lyrics_selection(snapshot.currentItem_);
    if (track_ && (view.state_ == LocalPlaybackState::Playing || view.state_ == LocalPlaybackState::Paused))
        observe_seek(*track_);
    return view;
}

LocalPlaybackSnapshot LocalPlaybackSession::Impl::playback_view()
{
    if (stopError_)
    {
        return {.state_ = LocalPlaybackState::OutputClosed, .error_ = stopError_};
    }
    if (pendingSeek_)
    {
        return {.state_ = LocalPlaybackState::Seeking};
    }
    if (track_ && (track_->savingItem_ || track_->itemSaveError_))
        return {.state_ = LocalPlaybackState::Opening};
    if (track_ && !track_->attempt_.cancellation_.is_cancelled() &&
        player_.snapshot().intent_ == app::PlaybackIntent::Pause && player_.snapshot().session_)
    {
        const auto control{track_->control_.load()};
        if (control == Control::Paused)
        {
            if (!player_.snapshot().pipelineRetained_)
            {
                /* en: Before first PCM there is no start record to bind the source. Audio has now paused
                 * with the decoded block retained, so Core can use its verified timeline even before resume.
                 * zh_CN: 首帧前没有起播记录绑定来源。Audio 已保留解码块并暂停，此时即可将已核验的时间线交给 Core。
                 */
                if (!track_->targetMs_ && !track_->checkpoint_)
                {
                    static_cast<void>(player_.handle(app::SourceResolved{track_->attempt_, track_->source()}));
                }
                static_cast<void>(player_.handle(app::OutputControlReady{track_->attempt_}));
            }
            if (const auto request{player_.snapshot().pendingPauseRequest_})
            {
                const auto paused{
                    player_.handle(app::PlaybackPaused{track_->attempt_, request, {app::RetainedOutput{}}})};
                if (paused && track_->nextWrite_ != domain::SteadyTimePoint::max())
                    save_running_checkpoint();
                /* en: Only a matching retained receipt authorizes the queued resume. Device loss goes
                 * through teardown instead and requires a fresh explicit retry.
                 * zh_CN: 仅匹配且保留管线的回执允许执行排队的恢复。设备丢失走收尾路径，须再次显式重试。 */
                if (std::exchange(track_->resumeAfterPause_, std::nullopt) == request && paused &&
                    !paused->pendingPauseRequest_ && paused->pipelineRetained_ &&
                    paused->state_ == app::PlaybackState::Paused)
                {
                    track_->control_.store(Control::ResumeRequested);
                    return {.state_ = LocalPlaybackState::Resuming};
                }
            }
            return {.state_      = LocalPlaybackState::Paused,
                    .positionMs_ = track_->positionMs_,
                    .durationMs_ = track_->durationMs_};
        }
        if (control == Control::Resumed)
        {
            static_cast<void>(player_.handle(app::ResumeCommand{}));
            track_->control_.store(Control::Running);
            if (std::exchange(track_->pauseAfterResume_, false) && pause())
                return {.state_ = LocalPlaybackState::Pausing};
        }
        else
        {
            return {.state_ = control == Control::PauseRequested ? LocalPlaybackState::Pausing
                                                                 : LocalPlaybackState::Resuming};
        }
    }
    const auto snapshot{player_.snapshot()};
    switch (snapshot.state_)
    {
    case app::PlaybackState::Idle:
        return {.state_ = track_ ? LocalPlaybackState::Stopping : LocalPlaybackState::Idle};
    case app::PlaybackState::Paused:
        return {.state_      = LocalPlaybackState::Paused,
                .error_      = releasedTrack_ && releasedTrack_->interrupted_
                                   ? std::optional{domain::ErrorCode::AudioDeviceUnavailable}
                                   : std::nullopt,
                .positionMs_ = snapshot.positionMs_,
                .durationMs_ = releasedTrack_ ? releasedTrack_->durationMs_.load() : snapshot.durationMs_.value_or(0)};
    case app::PlaybackState::Playing:
        if (domain::SteadyTimePoint::clock::now() >= track_->nextWrite_)
            save_running_checkpoint();
        return {.state_      = LocalPlaybackState::Playing,
                .positionMs_ = track_->positionMs_,
                .durationMs_ = track_->durationMs_};
    case app::PlaybackState::Seeking:
        return {.state_ = LocalPlaybackState::Seeking};
    case app::PlaybackState::Stopped:
        return {.state_ = track_      ? LocalPlaybackState::Stopping
                          : finished_ ? LocalPlaybackState::Finished
                                      : LocalPlaybackState::Stopped};
    case app::PlaybackState::Failed:
        return {.state_      = LocalPlaybackState::Failed,
                .error_      = snapshot.error_->code_,
                .messageKey_ = snapshot.error_->messageKey_};
    default:
        return {.state_ = LocalPlaybackState::Opening};
    }
}

LocalPlaybackSession::LocalPlaybackSession(std::filesystem::path worker, std::vector<std::byte> archive,
                                           std::optional<plugin::Ed25519PublicKey> key,
                                           std::unique_ptr<audio::IAudioOutput>    output,
                                           std::filesystem::path dataDirectory, ArchiveLoader archiveLoader,
                                           OutputDiscovery discover)
    : impl_{std::make_unique<Impl>(std::make_unique<LocalServices>(std::move(worker), std::move(archive), key,
                                                                   std::move(dataDirectory), std::move(archiveLoader)),
                                   std::move(output))},
      discover_{std::move(discover)}
{
}

LocalPlaybackSession::OutputDiscovery LocalPlaybackSession::output_discovery() const
{
    return discover_;
}

LocalPlaybackSession::~LocalPlaybackSession()
{
    try
    {
        static_cast<void>(shutdown());
    }
    catch (...)
    {
        /* en: CompositionRoot has released resources; explicit shutdown reports the failure.
 * zh_CN: 组合根已回收资源；由显式关停报告错误。
 */
    }
}

app::Status LocalPlaybackSession::start(audio::DeviceSelection selection)
{
    return impl_->start(std::move(selection));
}

bool LocalPlaybackSession::fixed_output() const noexcept
{
    return impl_->fixed_output();
}

const std::filesystem::path& LocalPlaybackSession::preferences_path() const noexcept
{
    return impl_->preferences_path();
}

bool LocalPlaybackSession::owns_settings() const noexcept
{
    return impl_->owns_settings();
}

app::Status
LocalPlaybackSession::read_output(std::move_only_function<void(domain::Result<std::string>) noexcept> completion)
{
    return impl_->read_output(std::move(completion));
}

app::Status LocalPlaybackSession::save_output(std::string id, std::string name,
                                              std::function<void(app::Status)> completion)
{
    return impl_->save_output(std::move(id), std::move(name), std::move(completion));
}

const app::OpenAudioOutput* LocalPlaybackSession::opened_audio_output() const noexcept
{
    return impl_->opened_audio_output();
}

std::shared_ptr<const audio::OutputDeviceView> LocalPlaybackSession::linked_device() const noexcept
{
    return impl_->linked_device();
}

app::Status LocalPlaybackSession::check_local_storage(std::move_only_function<void(app::Status) noexcept> completion)
{
    return impl_->check_local_storage(std::move(completion));
}

std::optional<int> LocalPlaybackSession::font_scale() const
{
    return impl_->font_scale();
}

app::Status LocalPlaybackSession::set_font_scale(int percent, std::function<void(app::Status)> completion)
{
    return impl_->set_font_scale(percent, std::move(completion));
}

std::optional<domain::AppearancePreferences> LocalPlaybackSession::appearance() const
{
    return impl_->appearance();
}

app::Status LocalPlaybackSession::set_appearance(domain::AppearancePreferences    preferences,
                                                 std::function<void(app::Status)> completion)
{
    return impl_->set_appearance(preferences, std::move(completion));
}

std::optional<domain::TrackId> LocalPlaybackSession::saved_track() const
{
    return impl_->saved_track();
}

app::Status LocalPlaybackSession::load_current_lyrics(LyricsCompletion completion)
{
    return impl_->load_current_lyrics(std::move(completion));
}

app::Status
LocalPlaybackSession::set_current_lyrics_offset(LocalLyricsSelection expected, std::int32_t offsetMs,
                                                std::move_only_function<void(app::Status) noexcept> completion)
{
    return impl_->set_current_lyrics_offset(expected, offsetMs, std::move(completion));
}

app::Status LocalPlaybackSession::load_local_library(LibraryCompletion completion)
{
    return impl_->load_local_library(std::move(completion));
}

app::Status LocalPlaybackSession::set_local_favorite(domain::TrackId track, bool favorite, LibraryCompletion completion)
{
    return impl_->set_local_favorite(track, favorite, std::move(completion));
}

app::Status LocalPlaybackSession::set_play_history_enabled(bool enabled, std::int64_t expectedRevision,
                                                           LibraryCompletion completion)
{
    return impl_->set_play_history_enabled(enabled, expectedRevision, std::move(completion));
}

app::Status LocalPlaybackSession::clear_play_history(LibraryCompletion completion)
{
    return impl_->clear_play_history(std::move(completion));
}

app::PluginApplicationService& LocalPlaybackSession::plugins() noexcept
{
    return *impl_;
}

app::Status LocalPlaybackSession::open_file(std::filesystem::path path, std::string displayName,
                                            LocalFileLifetime lifetime, std::optional<std::filesystem::path> lyrics,
                                            std::vector<std::filesystem::path> following)
{
    return impl_->open_file(std::move(path), std::move(displayName), lifetime, std::move(lyrics), std::move(following));
}

app::Status LocalPlaybackSession::queue_file(std::filesystem::path path, std::string displayName,
                                             app::QueueInsertion insertion, std::optional<std::filesystem::path> lyrics)
{
    return impl_->queue_file(std::move(path), std::move(displayName), insertion, std::move(lyrics));
}

std::vector<LocalQueueRowView> LocalPlaybackSession::queue() const
{
    return impl_->queue();
}

app::Status LocalPlaybackSession::next()
{
    return impl_->next();
}

app::Status LocalPlaybackSession::previous()
{
    return impl_->previous();
}

app::Status LocalPlaybackSession::play_queued(domain::QueueItemId item)
{
    return impl_->play_queued(item);
}

app::Status LocalPlaybackSession::clear_queue(domain::AggregateRevision revision)
{
    return impl_->clear_queue(revision);
}

app::Status LocalPlaybackSession::remove_queued(domain::QueueItemId item)
{
    return impl_->remove_queued(item);
}

app::Status LocalPlaybackSession::use_favorite(domain::TrackId track, bool play)
{
    return impl_->favorite_command(track, play, std::nullopt);
}

app::Status LocalPlaybackSession::reselect_favorite(domain::TrackId track, std::filesystem::path path,
                                                    std::optional<std::filesystem::path> lyrics)
{
    auto title{path.filename().string()};
    return impl_->favorite_command(track, false,
                                   plugin::LocalFileSelection{std::move(path), std::move(title), std::move(lyrics)});
}

app::Status LocalPlaybackSession::update_options(domain::PlaybackOptionsPatch patch)
{
    return impl_->update_options(patch);
}

app::Status LocalPlaybackSession::play_restored_from_start()
{
    return impl_->play_restored(false);
}

app::Status LocalPlaybackSession::resume_restored()
{
    return impl_->play_restored(true);
}

app::Status LocalPlaybackSession::pause()
{
    return impl_->pause();
}

app::Status LocalPlaybackSession::seek(std::uint32_t positionMs, std::optional<domain::QueueItemId> expectedItem)
{
    return impl_->seek(positionMs, expectedItem);
}

app::Status LocalPlaybackSession::seek_by(std::int64_t offsetMs, domain::QueueItemId expectedItem)
{
    return impl_->seek(app::SeekByCommand{offsetMs}, expectedItem);
}

app::Status LocalPlaybackSession::resume()
{
    return impl_->resume();
}

app::Status LocalPlaybackSession::stop()
{
    return impl_->stop();
}

void LocalPlaybackSession::Impl::observe_seek(const Track& track)
{
    /* en: Count a retained paused landing only once, even when the first PCM frame arrives on resume.
     * An abandoned generation never advances this serial. Ordinary clock samples are not seeks.
     * zh_CN: 暂停时已到达的位置只计一次，即使恢复后才收到首帧。已放弃的代次和普通时钟采样不推进序号。 */
    if (track.targetMs_ && lastSeekGeneration_ != track.attempt_.generation_ &&
        !track.attempt_.cancellation_.is_cancelled())
    {
        lastSeekGeneration_ = track.attempt_.generation_;
        ++seekSerial_;
    }
}

LocalMediaSnapshot LocalPlaybackSession::Impl::media_snapshot() const
{
    LocalMediaSnapshot result{.playback_ = player_.snapshot(), .title_ = {}, .seekSerial_ = seekSerial_};
    auto&              state{result.playback_};
    using enum app::PlaybackState;
    result.canControl_ =
        !closing_ && !stopError_ && root_.accepts_commands() && local_source_state() == app::PluginViewState::Enabled;
    const auto* item{find_queue_item(state.currentItem_)};
    if (item)
        result.title_ = item->title_;

    /* en: During a handoff the old output can still be draining. Read only the clock of this item
     * and generation. While seeking, Core owns the displayed target until Audio confirms the landing.
     * zh_CN: 交接时旧输出可能仍在排空。只读取当前项、当前代次的时钟。定位期间先显示 Core 的目标，
     * 直到 Audio 确认到达。 */
    const auto& track{track_ ? track_ : releasedTrack_};
    const bool  bound{track && state.currentItem_ == track->item_ && state.generation_ == track->attempt_.generation_};
    const bool  ready{bound && !pendingSeek_ && !pendingQueued_ && !pendingFile_};
    if (ready)
    {
        if (const auto duration{track->durationMs_.load()})
            state.durationMs_ = duration;
        if (track_ && (state.state_ == Playing || state.state_ == Paused))
            state.positionMs_ = track->positionMs_.load();
    }
    if (!result.canControl_)
        state.state_ = Stopped;
    const bool editable{result.canControl_ && queue_ && !queue_busy()};
    state.canGoNext_     &= editable;
    state.canGoPrevious_ &= editable;
    state.canPlay_ &=
        result.canControl_ && (state.session_.has_value() || item || (ready && releasedTrack_) || state.canGoNext_);
    result.canPause_ =
        result.canControl_ && ready && track_ &&
        (state.state_ == Playing || state.state_ == Paused ||
         ((state.state_ == Resolving || state.state_ == Buffering) && (!track->targetMs_ || state.pipelineRetained_)));
    if (result.canPause_ && state.state_ == Paused && !track_->attempt_.cancellation_.is_cancelled())
    {
        const auto control{track_->control_.load()};
        result.resumePending_ =
            !track_->pauseAfterResume_ &&
            (track_->resumeAfterPause_ || control == Control::ResumeRequested || control == Control::Resumed);
    }
    state.canSeek_ &= result.canControl_ && ready && !queueEditPending_ && !track->savingItem_ &&
                      !track->itemSaveError_ && track->durationMs_ &&
                      (state.state_ == Playing || state.state_ == Paused) &&
                      (!track_ || track->control_ == Control::Running || track->control_ == Control::Paused);
    return result;
}

LocalMediaSnapshot LocalPlaybackSession::media_snapshot() const
{
    return impl_->media_snapshot();
}

LocalPlaybackSnapshot LocalPlaybackSession::poll()
{
    return impl_->poll();
}

app::Status LocalPlaybackSession::shutdown()
{
    return impl_->shutdown();
}

} /* namespace tone_ferry::platform::arch */
