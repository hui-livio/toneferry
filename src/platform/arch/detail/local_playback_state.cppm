module ToneFerry.Platform.Arch.LocalPlaybackSession:State;

import :Api;
import :Services;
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
using namespace playback_detail;

class LocalPlaybackSession::Impl final : public app::PluginApplicationService
{
public:
    Impl(std::unique_ptr<LocalServices> services, std::unique_ptr<audio::IAudioOutput> output);

    app::Status start(audio::DeviceSelection selection);

    const app::OpenAudioOutput* opened_audio_output() const noexcept;

    app::Status check_local_storage(std::move_only_function<void(app::Status) noexcept> completion);

    std::optional<int> font_scale() const;

    std::optional<domain::AppearancePreferences> appearance() const;

    app::Status set_font_scale(int percent, std::function<void(app::Status)> completion);

    app::Status set_appearance(domain::AppearancePreferences preferences, std::function<void(app::Status)> completion);

    auto linked_device() const noexcept
    {
        return closing_ || stopError_ ? nullptr : root_.linked_device();
    }

    bool fixed_output() const noexcept
    {
        return fixedOutput_;
    }

    const std::filesystem::path& preferences_path() const noexcept
    {
        return services_.preferences_path();
    }

    bool owns_settings() const noexcept
    {
        return root_.accepts_commands() && !services_.preferences_path().empty();
    }

    app::Status read_output(std::move_only_function<void(domain::Result<std::string>) noexcept> completion)
    {
        if (!completion)
            return failure(domain::ErrorCode::InvalidArgument, "settings.emptyCompletion");
        if (closing_ || !owns_settings())
            return failure(domain::ErrorCode::InvalidState, "settings.unavailable");
        auto id{std::make_shared<std::string>()};
        return root_.post(
            app::WorkerDomain::Database, operation(domain::SteadyTimePoint::clock::now() + 5s),
            [this, id](const domain::OperationContext&, std::stop_token) -> app::Status {
                auto saved{services_.database().load_output_device()};
                if (!saved)
                    return std::unexpected{std::move(saved.error())};
                *id = std::move(*saved);
                return {};
            },
            [id, completion = std::move(completion)](domain::OperationId, app::Status status) mutable noexcept {
                if (status)
                    completion(std::move(*id));
                else
                    completion(std::unexpected{std::move(status.error())});
            });
    }

    app::Status save_output(std::string id, std::string name, std::function<void(app::Status)> completion)
    {
        return post_appearance(
            [this, id = std::move(id), name = std::move(name)](std::int64_t revision) {
                return services_.database().set_output_device(id, name, revision);
            },
            std::move(completion));
    }

    app::Status post_appearance(auto save, std::function<void(app::Status)> completion)
    {
        if (closing_ || !scale_ || !root_.accepts_commands())
            return failure(domain::ErrorCode::InvalidState, "settings.unavailable");
        if (!completion)
            return failure(domain::ErrorCode::InvalidArgument, "settings.emptyCompletion");
        if (savingScale_)
            return failure(domain::ErrorCode::Busy, "settings.saving");
        /* en: Hand the committed snapshot back through the completion queue; the UI never reads the connection.
         * zh_CN: 通过终态队列交回已提交快照，UI 不访问连接。
         */
        auto saved{std::make_shared<std::optional<core::data::FontScaleSnapshot>>()};
        auto posted{root_.post(
            app::WorkerDomain::Database, operation(domain::SteadyTimePoint::clock::now() + 5s),
            [this, saved, save, revision = scale_->revision_](const domain::OperationContext&,
                                                              std::stop_token) -> app::Status {
                auto result{save(revision)};
                if (!result)
                {
                    if (result.error().code_ == domain::ErrorCode::Conflict)
                    {
                        /* en: Refresh for the user's next decision, never retry a conflicting edit implicitly.
                           zh_CN: 为用户下一次选择刷新快照，绝不自动重试有冲突的编辑。 */
                        auto current{services_.load_scale()};
                        if (!current)
                            return std::unexpected{std::move(current.error())};
                        *saved = *current;
                    }
                    return std::unexpected{std::move(result.error())};
                }
                *saved = *result;
                return {};
            },
            [this, saved, completion = std::move(completion)](domain::OperationId, app::Status result) noexcept {
                savingScale_ = false;
                if (*saved)
                    scale_ = **saved;
                completion(std::move(result));
            })};
        savingScale_ = posted.has_value();
        return posted;
    }

    std::optional<domain::TrackId> saved_track() const;

    app::Status search_local(std::string query, bool append, SearchCompletion completion);

    void cancel_local_search() noexcept;

    app::Status play_search_result(std::string_view key);

    app::Status load_current_lyrics(LyricsCompletion completion);

    app::Status set_current_lyrics_offset(LocalLyricsSelection expected, std::int32_t offsetMs,
                                          std::move_only_function<void(app::Status) noexcept> completion);

    app::Status load_local_library(LibraryCompletion completion);

    app::Status set_local_favorite(domain::TrackId track, bool favorite, LibraryCompletion completion);

    app::Status set_play_history_enabled(bool enabled, std::int64_t revision, LibraryCompletion completion);

    app::Status clear_play_history(LibraryCompletion completion);

    app::PluginViewState local_source_state() const noexcept override
    {
        using enum app::PluginViewState;
        if (closing_)
            return Unavailable;
        /* en: Disposal and audio teardown run on different lanes. Do not offer Enable until both have settled.
         * zh_CN: Worker 释放与音频收尾分属不同执行域；两者都完成后才允许启用。
         */
        return track_ && (workerState_ == Disabled || workerState_ == Unavailable) ? Disabling : workerState_;
    }

    app::Status set_local_source_enabled(bool enabled) override
    {
        using enum app::PluginViewState;
        const auto state{local_source_state()};
        if (closing_ || !root_.accepts_commands())
            return failure(domain::ErrorCode::InvalidState, "local_playback.closed");
        if (state == Enabling || state == Disabling)
            return failure(domain::ErrorCode::Busy, "local_playback.provider_changing");
        if (state == (enabled ? Enabled : Disabled))
            return {};
        const auto playback{player_.snapshot().state_};
        if (!enabled && (playback == app::PlaybackState::Ended ||
                         (track_ && playback != app::PlaybackState::Idle && playback != app::PlaybackState::Stopped)))
        {
            if (auto stopped{stop()}; !stopped)
                return stopped;
        }
        /* en: Queue disposal behind already admitted plugin work. Its bounded shutdown budget starts on the lane,
         * not while waiting in the queue. Enable always starts a freshly verified worker after disposal.
         * zh_CN: 释放任务排在已准入的插件任务之后，限时从实际收尾开始计算。释放后启用必须重新验签并启动 Worker。
         */
        auto posted{root_.post(
            app::WorkerDomain::Plugin,
            operation(enabled ? domain::SteadyTimePoint::clock::now() + 5s : domain::SteadyTimePoint::max()),
            [this, enabled](const domain::OperationContext& current, std::stop_token stop) {
                const std::stop_callback cancel{stop, [&current] { current.cancellation_.cancel(); }};
                return services_.change_provider(enabled, current);
            },
            [this, enabled](domain::OperationId, app::Status result) noexcept {
                if (!enabled && !closing_)
                    services_.set_disable_pending(false);
                workerState_ = !result ? Unavailable : enabled ? Enabled : Disabled;
                if (closing_ && !enabled && !result)
                {
                    /* en: A canceled graceful reply is fine after forced termination or handoff to the reaper.
                     * Keep actual disposal or signal failures visible to the caller of shutdown.
                     * zh_CN: 强制终止或移交回收后无需正常回复；关停调用方仍须收到释放或发送信号失败。
                     */
                    auto&      error{result.error()};
                    const auto cleanup{error.safeDetails_.find("workerCleanup")};
                    if (error.code_ != domain::ErrorCode::Cancelled ||
                        (cleanup != error.safeDetails_.end() && cleanup->second != "pending_reap"))
                    {
                        closingDisposeError_.emplace(std::move(error));
                    }
                }
            })};
        if (posted)
        {
            workerState_ = enabled ? Enabling : Disabling;
            if (!enabled)
            {
                services_.set_disable_pending(true);
                ++sourceEpoch_;
                cancel_local_search();
            }
        }
        return posted;
    }

    app::Status open_file(std::filesystem::path path, std::string displayName, LocalFileLifetime lifetime,
                          std::optional<std::filesystem::path> lyrics, std::vector<std::filesystem::path> following);

    app::Status queue_file(std::filesystem::path path, std::string displayName, app::QueueInsertion insertion,
                           std::optional<std::filesystem::path> lyrics);

    std::vector<LocalQueueRowView> queue() const;

    app::Status next();

    app::Status previous();

    app::Status play_queued(domain::QueueItemId item);

    app::Status remove_queued(domain::QueueItemId id);
    app::Status clear_queue(domain::AggregateRevision revision);

    app::Status favorite_command(domain::TrackId track, bool play,
                                 std::optional<plugin::LocalFileSelection> replacement);

    app::Status update_options(domain::PlaybackOptionsPatch patch);

    app::Status play_restored(bool resumeSaved);

    app::Status pause();

    app::Status seek(std::variant<std::uint32_t, app::SeekByCommand> request,
                     std::optional<domain::QueueItemId>              expectedItem = std::nullopt);

    app::Status resume();

    app::Status stop();

    LocalPlaybackSnapshot poll();

    LocalPlaybackSnapshot playback_view();

    LocalMediaSnapshot media_snapshot() const;

    void observe_seek(const Track& track);

    app::Status shutdown();

private:
    static app::PlaybackItem playback_item(const data::LocalQueueItem& item);

    std::optional<LocalLyricsSelection> lyrics_selection(std::optional<domain::QueueItemId> item) const noexcept;

    const data::LocalQueueItem* find_queue_item(std::optional<domain::QueueItemId> id) const noexcept;

    void commit_queue(data::LocalQueueSnapshot snapshot);

    void play_inserted(const data::LocalQueueSnapshot& committed, domain::QueueItemId item,
                       domain::PlaybackGeneration generation, std::uint64_t epoch);

    app::Status queue_ready() const;

    bool queue_busy() const noexcept;

    bool can_refresh_queue(const data::LocalQueueSnapshot& fresh) const;

    app::Status write_queue(domain::OperationContext context, auto work, auto applied, bool editingOptions = false)
    {
        auto reply{std::make_shared<std::optional<data::LocalQueueSnapshot>>()};
        auto posted{root_.post(
            app::WorkerDomain::Database, context,
            [this, reply, work = std::move(work)](const domain::OperationContext& request,
                                                  std::stop_token                 stop) -> app::Status {
                const std::stop_callback cancel{stop, [&request] { request.cancellation_.cancel(); }};
                auto                     changed{work(request)};
                if (!changed)
                {
                    if (changed.error().code_ == domain::ErrorCode::Conflict)
                        if (auto fresh{services_.database().load_local_queue()})
                            reply->emplace(std::move(*fresh));
                    return std::unexpected{std::move(changed.error())};
                }
                reply->emplace(std::move(*changed));
                return {};
            },
            [this, reply, applied = std::move(applied), editingOptions](domain::OperationId,
                                                                        app::Status status) noexcept {
                queueEditPending_ = false;
                try
                {
                    if (!status)
                    {
                        queueError_ = std::move(status.error());
                        /* en: A rejected options edit keeps the committed mode and its pending EOF handoff.
                         * zh_CN: 设置写入遭拒时保留原模式及已在等待的曲终交接。 */
                        if (editingOptions && queueError_->code_ != domain::ErrorCode::Conflict)
                            queueError_->messageKey_ = "queue.optionsNotSaved";
                        if (!editingOptions && player_.snapshot().state_ == app::PlaybackState::Ended)
                            static_cast<void>(player_.handle(app::StopCommand{}));
                        if (*reply && can_refresh_queue(**reply))
                        {
                            commit_queue(std::move(**reply));
                            queueError_->messageKey_ = "queue.conflictRefreshed";
                        }
                        return;
                    }
                    /* en: Project the committed edit only after its write succeeds; a conflict never cancels audio.
                     * zh_CN: 仅在写入成功后投影已提交变更；冲突不会取消音频。 */
                    applied(**reply);
                    commit_queue(std::move(**reply));
                    if (!closing_)
                        launch_pending_queued();
                }
                catch (...)
                {
                    queueError_ = failure(domain::ErrorCode::Internal, "queue.apply").error();
                }
            })};
        queueEditPending_ = posted.has_value();
        return posted;
    }

    app::Status edit_selection(std::optional<domain::QueueItemId> current, std::optional<domain::QueueItemId> removed,
                               auto applied)
    {
        return write_queue(
            operation(domain::SteadyTimePoint::clock::now() + 5s),
            [this, current, removed, expected = queue_->revision_](const domain::OperationContext& request) {
                return services_.database().edit_local_queue_selection(current, removed, expected, request.deadline_,
                                                                       request.cancellation_.observe());
            },
            std::move(applied));
    }

    app::Status select_queued(domain::QueueItemId id, bool play = false);

    app::Status apply_queued_selection(const data::LocalQueueItem& item, bool play);

    void recover_selection(const data::LocalQueueSnapshot& committed, domain::ServiceError error);

    void handoff_queued(const data::LocalQueueItem* committedItem = nullptr);

    void launch_pending_queued();

    app::Status start_queued(const data::LocalQueueItem& item, bool resumeSaved = false, bool sealFromStart = true);

    app::Status restart_track(std::shared_ptr<Track> track, std::optional<std::uint32_t> target);

    app::Status post_library(auto work, LibraryCompletion completion)
    {
        if (closing_ || !root_.accepts_commands() || !services_.persists_selection(LocalFileLifetime::UserSelection))
            return failure(domain::ErrorCode::InvalidState, "library.unavailable");
        if (!completion)
            return failure(domain::ErrorCode::InvalidArgument, "library.emptyCompletion");
        /* en: Submit already published starts before edits, so clearing or disabling observes their writes in FIFO order.
         * zh_CN: 在编辑前投递已发布的起播事件，使清空或关闭按队列顺序处理这些写入。 */
        if (track_ && !track_->attempt_.cancellation_.is_cancelled())
            publish_start();
        auto reply{std::make_shared<domain::LocalLibrarySnapshot>()};
        return root_.post(
            app::WorkerDomain::Database, operation(domain::SteadyTimePoint::clock::now() + 5s),
            [this, work, reply](const domain::OperationContext&, std::stop_token) -> app::Status {
                auto result{std::invoke(work, services_.database())};
                if (!result)
                    return std::unexpected{std::move(result.error())};
                *reply = std::move(*result);
                return {};
            },
            [reply, completion = std::move(completion)](domain::OperationId, app::Status status) mutable noexcept {
                if (status)
                    completion(std::move(*reply));
                else
                    completion(std::unexpected{std::move(status.error())});
            });
    }

    void publish_start();

    void arm_checkpoints(Track& track) noexcept;

    void save_new_item(const std::shared_ptr<Track>& track, const NewQueueItem& selection);

    static std::optional<audio::AudioClockSnapshot> take_clock_sample(Track& track);

    bool accept_checkpoint_clock(const Track& track, const std::optional<audio::AudioClockSnapshot>& sample);

    app::Status queue_checkpoint(const app::PlaybackCheckpoint& playback, domain::AggregateRevision revision,
                                 const domain::OperationContext& context, app::DomainCompletion completion);

    void save_terminal_checkpoint(const app::PlaybackCheckpoint& playback, domain::AggregateRevision revision) noexcept;

    void save_running_checkpoint();

    app::Status submit(std::shared_ptr<Track> track, std::optional<plugin::LocalFileSelection> selection,
                       std::optional<core::data::LocalQueueItem> restored = std::nullopt, bool resumeSaved = false,
                       bool sealFromStart = true);

    void complete_track(const std::shared_ptr<Track>& completed);

    void finish(Track& track, app::Status result) noexcept;

    std::optional<domain::ServiceError>                      closingDisposeError_{};
    app::PluginViewState                                     workerState_{app::PluginViewState::Unavailable};
    LocalServices&                                           services_;
    app::CompositionRoot                                     root_;
    app::PlayerService                                       player_;
    std::shared_ptr<Track>                                   track_;
    std::optional<domain::ErrorCode>                         stopError_{};
    std::optional<std::uint32_t>                             pendingSeek_{};
    std::optional<plugin::LocalFileSelection>                pendingFile_{};
    std::optional<core::data::FontScaleSnapshot>             scale_;
    std::optional<data::LocalQueueSnapshot>                  queue_;
    std::optional<domain::ServiceError>                      queueError_;
    std::optional<data::LocalQueueItem>                      pendingQueued_;
    std::shared_ptr<Track>                                   releasedTrack_;
    bool                                                     queueEditPending_{};
    std::uint64_t                                            sourceEpoch_{};
    std::optional<domain::OperationId>                       lyricsRequest_;
    std::optional<domain::OperationContext>                  searchRequest_;
    std::string                                              searchQuery_;
    plugin::ProviderGeneration                               searchGeneration_;
    std::optional<domain::LocalAssetId>                      nextSearch_;
    std::map<std::string, domain::LocalAssetId, std::less<>> searchResults_;
    bool                                                     savingScale_{};
    std::optional<domain::PlaybackGeneration>                lastSeekGeneration_;
    std::uint64_t                                            seekSerial_{};
    bool                                                     finished_{};
    bool                                                     fixedOutput_{};
    bool                                                     closing_{};
};

} /* namespace tone_ferry::platform::arch */
