module ToneFerry.Platform.Arch.LocalPlaybackSession;

import ToneFerry.Core.Data;
import ToneFerry.Platform.Arch.Detail.DatabaseCall;
import ToneFerry.Platform.Arch.LocalFileHost;
import ToneFerry.Platform.Arch.LocalLyrics;
import ToneFerry.Platform.Arch.LocalLyricsCache;
import ToneFerry.Platform.FFmpeg.LocalFlacDecoder;
import ToneFerry.Platform.QuickJS;

namespace tone_ferry::platform::arch
{
namespace
{
namespace app     = core::application;
namespace audio   = core::audio;
namespace data    = core::data;
namespace domain  = core::domain;
namespace plugin  = core::plugin;
namespace quickjs = platform::quickjs;
using namespace std::chrono_literals;
constexpr auto kCheckpointInterval{2s};

app::Status failure(domain::ErrorCode code, std::string_view key, std::optional<domain::OperationId> operation = {})
{
    return std::unexpected(domain::ServiceError{
        .code_ = code, .messageKey_ = std::string{key}, .operation_ = operation, .safeDetails_ = {}});
}

domain::OperationContext operation(domain::SteadyTimePoint deadline, domain::CancellationToken cancellation = {})
{
    return {.operationId_  = domain::OperationId{domain::Uuid::random_v4()},
            .deadline_     = deadline,
            .cancellation_ = std::move(cancellation),
            .retryBudget_  = {}};
}

struct LocalPlayStart
{
    domain::PlaybackSessionId session_;
    domain::TrackId           track_;
    domain::SourceId          source_;
};

class LocalServices final : public app::ICompositionServices
{
public:
    LocalServices(std::filesystem::path worker, std::vector<std::byte> archive,
                  std::optional<plugin::Ed25519PublicKey> key, std::filesystem::path dataDirectory)
        : dataDirectory_{std::move(dataDirectory)}, worker_{std::move(worker)}, archive_{std::move(archive)}, key_{key}
    {
    }

    void attach_storage(app::CompositionRoot& root)
    {
        if (dataDirectory_.empty())
            return;
        const auto post{
            [&root](const domain::OperationContext& context, app::DomainWork work, app::DomainCompletion completion) {
                return root.post(app::WorkerDomain::Database, context, std::move(work), std::move(completion));
            }};
        readQueue_ = [this, post](const domain::OperationContext& context) {
            return detail::on_database(post, context, [this] { return database_->load_local_queue(); });
        };
        readLyricsOffset_ = [this, post](domain::TrackId track, const domain::OperationContext& context) {
            return detail::on_database(post, context, [this, track] { return database_->load_lyrics_offset(track); });
        };
        readFavorite_ = [this, post](domain::TrackId track, const domain::ProviderId& owner,
                                     const domain::OperationContext& request) {
            return detail::on_database(post, request,
                                       [this, track, owner] { return database_->local_favorite_source(track, owner); });
        };
        assetStore_ = LocalAssetStore{
            .stage_ =
                [this, post](domain::LocalAssetId asset, const domain::ProviderId& owner,
                             const core::data::LocalAssetSelection& selection,
                             const domain::OperationContext&        context) {
                    return detail::on_database(post, context, [this, asset, owner, selection] {
                        return database_->stage_local_asset(asset, owner, selection);
                    });
                },
            .load_ =
                [this, post](domain::LocalAssetId asset, const domain::ProviderId& owner,
                             const domain::OperationContext& context) {
                    return detail::on_database(post, context, [this, asset, owner] {
                        return database_->load_active_local_asset(asset, owner);
                    });
                },
            .revoked_ =
                [this, post](domain::LocalAssetId asset, const domain::ProviderId& owner,
                             const domain::OperationContext& context) {
                    return detail::on_database(
                        post, context, [this, asset, owner] { return database_->local_asset_revoked(asset, owner); });
                },
            .change_ =
                [this, post](domain::LocalAssetId asset, const domain::ProviderId& owner,
                             core::data::LocalAssetChange change, const domain::OperationContext& context) {
                    auto request{context};
                    if (change == core::data::LocalAssetChange::DiscardStaged)
                    {
                        /* en: Rollback only deletes an inactive row and must be attempted even after cancellation.
                     * zh_CN: 回滚仅删除未激活记录，即使调用已取消也须尝试。 */
                        request.cancellation_ = {};
                        request.deadline_     = domain::SteadyTimePoint::clock::now() + 5s;
                    }
                    return detail::on_database(post, request, [this, asset, owner, change] {
                        return database_->change_local_asset(asset, owner, change);
                    });
                }};
        storageReader_ = [this, post](const quickjs::StorageScope& scope, std::string_view key,
                                      const domain::OperationContext& context) {
            return detail::on_database(post, context, [this, scope = storage_scope(scope), key = std::string{key}] {
                return database_->get_plugin_storage(scope, key);
            });
        };
        storageWriter_ = [this, post](const quickjs::StorageScope& scope, std::vector<quickjs::StorageWrite> writes,
                                      const domain::OperationContext& context) {
            std::vector<core::data::PluginStorageChange> changes;
            changes.reserve(writes.size());
            for (auto& write : writes)
                changes.push_back({std::move(write.key_), std::move(write.value_)});
            return detail::on_database(post, context,
                                       [this, scope = storage_scope(scope), changes = std::move(changes)] {
                                           return database_->apply_plugin_storage(scope, changes);
                                       });
        };
    }

    std::unique_ptr<plugin::LocalMediaHost> make_track_host(LocalFileLifetime lifetime) const
    {
        return persists_selection(lifetime) ? make_local_file_host(assetStore_) : make_local_file_host();
    }

    bool persists_selection(LocalFileLifetime lifetime) const noexcept
    {
        return lifetime == LocalFileLifetime::UserSelection && !dataDirectory_.empty();
    }

    app::Status start_plugin_worker() override
    {
        return ensure_provider(operation(domain::SteadyTimePoint::clock::now() + 5s));
    }

    app::Status ensure_provider(const domain::OperationContext& context)
    {
        if (provider_)
        {
            return {};
        }
        if (!key_ || archive_.empty())
        {
            return failure(domain::ErrorCode::Forbidden, "local_playback.local_provider_unconfigured");
        }
        auto session{
            quickjs::LocalProviderSession::start(worker_, archive_, key_, context, {}, storageReader_, storageWriter_)};
        if (!session)
        {
            return std::unexpected(std::move(session.error()));
        }
        provider_ = std::move(*session);
        return {};
    }

    app::Status stop_plugin_worker(domain::SteadyTimePoint deadline) override
    {
        return dispose_provider(operation(deadline));
    }

    app::Status dispose_provider(const domain::OperationContext& context)
    {
        lyricsCache_.clear();
        const auto provider{std::move(provider_)};
        return provider ? provider->shutdown(context) : app::Status{};
    }

    app::Status open_storage() override
    {
        if (dataDirectory_.empty())
            return {};
        auto opened{core::data::DatabaseService::open(dataDirectory_)};
        if (!opened)
            return std::unexpected{std::move(opened.error())};
        database_ = std::move(*opened);
        auto loaded{database_->load_font_scale()};
        if (!loaded)
            return std::unexpected{std::move(loaded.error())};
        startupScale_ = *loaded;
        auto queue{database_->load_local_queue()};
        if (!queue)
            return std::unexpected{std::move(queue.error())};
        startupQueue_.emplace(std::move(*queue));
        return {};
    }

    auto take_startup_queue()
    {
        return std::exchange(startupQueue_, std::nullopt);
    }

    auto startup_scale() const
    {
        return startupScale_;
    }

    auto read_queue(const domain::OperationContext& context) const
    {
        return readQueue_(context);
    }

    auto lyrics_offset(domain::TrackId track, const domain::OperationContext& context) const
    {
        return readLyricsOffset_(track, context);
    }

    auto favorite_source(domain::TrackId track, const domain::ProviderId& owner,
                         const domain::OperationContext& request) const
    {
        return readFavorite_(track, owner, request);
    }

    auto load_scale() const
    {
        return database_->load_font_scale();
    }

    data::DatabaseService& database()
    {
        return *database_;
    }

    app::Status record_play(LocalPlayStart start)
    {
        return database_->record_local_play(start.session_, start.track_, start.source_);
    }

    void stage_final_play(LocalPlayStart start)
    {
        pendingHistory_.push_back(start);
    }

    void notify_closing() noexcept override
    {
    }

    app::Status quiesce_work(domain::SteadyTimePoint) noexcept override
    {
        return {};
    }

    void stage_final_playback(app::PlaybackCheckpoint checkpoint, domain::AggregateRevision revision,
                              std::optional<domain::OperationId> write = std::nullopt) noexcept
    {
        finalPlayback_      = std::move(checkpoint);
        finalQueueRevision_ = revision;
        finalWrite_         = write;
    }

    void acknowledge_final_playback(domain::OperationId write) noexcept
    {
        if (finalWrite_ == write)
            clear_final_playback();
    }

    void update_final_queue(const data::LocalQueueSnapshot& queue) noexcept
    {
        if (finalQueueRevision_ && *finalQueueRevision_ < queue.revision_)
        {
            if (finalPlayback_.item_ == queue.current_)
                finalQueueRevision_ = queue.revision_;
            else
                clear_final_playback();
        }
    }

    domain::Result<app::PlaybackCheckpoint> capture_playback_state(const domain::Result<audio::OutputTiming>&,
                                                                   domain::SteadyTimePoint) override
    {
        return finalPlayback_;
    }

    app::Status save_playback_state(app::PlaybackCheckpoint checkpoint, domain::SteadyTimePoint deadline) override
    {
        app::Status result;
        if (database_ && finalQueueRevision_ && checkpoint.item_ && checkpoint.track_)
            result = write_checkpoint({*checkpoint.item_, *checkpoint.track_}, *finalQueueRevision_,
                                      checkpoint.position_, deadline);
        for (const auto start : std::exchange(pendingHistory_, {}))
        {
            if (domain::SteadyTimePoint::clock::now() >= deadline)
                return result ? failure(domain::ErrorCode::DeadlineExceeded, "library.record") : result;
            if (auto saved{record_play(start)}; !saved && result)
                result = std::move(saved);
        }
        return result;
    }

    app::Status write_checkpoint(const data::LocalQueueItem& item, domain::AggregateRevision revision,
                                 const std::optional<app::SavedPlaybackPosition>& saved,
                                 domain::SteadyTimePoint deadline, domain::CancellationView cancellation = {})
    {
        return database_->save_local_queue_checkpoint(item, revision, saved.transform([](const auto& position) {
            return data::LocalQueueCheckpoint{position.source_, position.edition_, position.positionMs_};
        }),
                                                      deadline, cancellation);
    }

    domain::Result<data::LocalQueueSnapshot> insert_selection(const data::LocalQueueItem& item,
                                                              domain::LocalAssetId asset, domain::SourceId source,
                                                              domain::AggregateRevision       revision,
                                                              const domain::OperationContext& context,
                                                              data::LocalQueueInsertMode      mode)
    {
        return database_->insert_local_playback(item, asset, source, *context.provider_, revision, context.deadline_,
                                                context.cancellation_.observe(), mode);
    }

    app::Status checkpoint_storage(domain::SteadyTimePoint deadline) override
    {
        return database_ ? database_->checkpoint(deadline) : app::Status{};
    }

    void close_storage() noexcept override
    {
        database_.reset();
    }

    void release_platform() noexcept override
    {
    }

    void discard_failed_provider(domain::ErrorCode error) noexcept
    {
        /* en: A cancelled or failed exchange can close the Worker channel; retry through normal verification.
 * zh_CN: 取消或通信失败可能关闭 Worker 通道；下次仍走正常验签流程。
 */
        if (error != domain::ErrorCode::Unsupported)
        {
            lyricsCache_.clear();
            provider_.reset();
        }
    }

    LocalLyricsCache& lyrics_cache() noexcept
    {
        return lyricsCache_;
    }

    quickjs::LocalProviderSession& provider() noexcept
    {
        return *provider_;
    }

private:
    void clear_final_playback() noexcept
    {
        finalQueueRevision_.reset();
        finalPlayback_ = {};
        finalWrite_.reset();
    }

    static core::data::PluginStorageScope storage_scope(const quickjs::StorageScope& scope)
    {
        return {scope.plugin_, scope.version_, scope.quotaBytes_, scope.maxKeys_};
    }

    std::function<domain::Result<data::LocalQueueSelection>(domain::TrackId, const domain::ProviderId&,
                                                            const domain::OperationContext&)>
                                                                                                   readFavorite_;
    std::function<domain::Result<std::int32_t>(domain::TrackId, const domain::OperationContext&)>  readLyricsOffset_;
    std::function<domain::Result<core::data::LocalQueueSnapshot>(const domain::OperationContext&)> readQueue_;
    LocalAssetStore                                                                                assetStore_;
    quickjs::StorageWriter                                                                         storageWriter_;
    quickjs::StorageHost                                                                           storageReader_;
    std::filesystem::path                                                                          dataDirectory_;
    std::unique_ptr<core::data::DatabaseService>                                                   database_;
    std::optional<core::data::FontScaleSnapshot>                                                   startupScale_;
    std::optional<data::LocalQueueSnapshot>                                                        startupQueue_{};
    app::PlaybackCheckpoint                                                                        finalPlayback_{};
    std::optional<domain::AggregateRevision>       finalQueueRevision_{};
    std::optional<domain::OperationId>             finalWrite_{};
    std::vector<LocalPlayStart>                    pendingHistory_;
    std::filesystem::path                          worker_;
    std::vector<std::byte>                         archive_;
    std::optional<plugin::Ed25519PublicKey>        key_;
    std::unique_ptr<quickjs::LocalProviderSession> provider_;
    LocalLyricsCache                               lyricsCache_;
};

enum class Control
{
    Running,
    PauseRequested,
    Paused,
    ResumeRequested,
    Resumed
};

struct NewQueueItem
{
    data::LocalQueueItem      item_;
    domain::AggregateRevision expectedRevision_{};
};

struct Track
{
    app::PlaybackEventContext attempt_;
    /* en: Keep short-lived references scoped to this track, even when the authorization is durable.
     * zh_CN: 即使授权持久化，短期引用仍仅随本次曲目存活。 */
    std::unique_ptr<plugin::LocalMediaHost>  host_;
    std::optional<domain::LocalAssetId>      asset_{};
    std::optional<domain::SourceId>          sourceId_{};
    std::optional<domain::MediaVersionId>    version_{};
    std::optional<domain::AggregateRevision> queueRevision_{};
    std::optional<domain::AggregateRevision> resolvedRevision_{};
    domain::QueueItemId                      item_;
    std::optional<NewQueueItem>              newItem_{};
    std::optional<std::uint32_t>             targetMs_{};
    std::optional<app::RestoreRequestId>     restoreRequest_{};
    std::atomic<std::uint32_t>               durationMs_{};
    std::atomic<std::uint32_t>               positionMs_{};

    app::PlaybackSource source() const
    {
        const auto id{sourceId_.value_or(domain::SourceId{asset_->value()})};
        return {
            id,
            version_.has_value() || durationMs_.load() != 0,
            {.extent_ = domain::MediaExtent::FullTrack, .version_ = version_}
        };
    }

    Track(app::PlaybackEventContext attempt, std::unique_ptr<plugin::LocalMediaHost> host, domain::QueueItemId item)
        : attempt_{std::move(attempt)}, host_{std::move(host)}, item_{item}
    {
    }

    bool can_checkpoint() const noexcept
    {
        /* en: A content hash alone does not make a FLAC offset seekable.
         * zh_CN: 仅有内容哈希不能证明 FLAC 偏移可定位。 */
        return queueRevision_ && version_ && durationMs_.load() != 0;
    }

    plugin::LocalMediaHost::ByteStream       stream_;
    std::optional<app::OutputCheckpoint>     checkpoint_{};
    bool                                     preciseDrain_{};
    std::optional<domain::ErrorCode>         stopError_{};
    std::atomic<float>                       requestedGain_{1.0F};
    float                                    appliedGain_{-1.0F};
    std::atomic<bool>                        startReady_{};
    std::atomic<Control>                     control_{Control::Running};
    std::mutex                               clockMutex_;
    std::optional<audio::AudioClockSnapshot> clockSample_;
    domain::SteadyTimePoint                  nextWrite_{domain::SteadyTimePoint::max()};
    std::optional<std::uint32_t>             lastQueuedPosition_;
    domain::CancellationToken                ioCancellation_;
    bool                                     savingItem_{};
    bool                                     historyObserved_{};
    std::optional<domain::ServiceError>      itemSaveError_{};
    std::optional<app::Status>               deferredAudio_{};
};

bool observe_position(Track& track, audio::AudioClock& clock, audio::OutputTiming timing,
                      std::uint64_t paddingFrames = 0, bool finalBeforePause = false)
{
    if (paddingFrames != 0)
    {
        /* en: Padding is a FIFO suffix. Remove it from the queue first, then from consumption and estimated latency.
         * zh_CN: 补入的静音位于队列末尾；先从排队帧扣除，再扣除已消费的静音，并折减估算延迟。
         */
        const auto queuedPadding{std::min(timing.queuedFrames_, paddingFrames)};
        timing.queuedFrames_   -= queuedPadding;
        timing.renderedFrames_ -= std::min(timing.renderedFrames_, paddingFrames - queuedPadding);
        const auto paddingMs{static_cast<std::uint32_t>(paddingFrames * 1000 / clock.snapshot().sampleRate_)};
        timing.latencyMs_ -= std::min(timing.latencyMs_, paddingMs);
    }
    if (!clock.observe({track.attempt_.session_, track.attempt_.generation_,
                        timing.renderedFrames_ + timing.queuedFrames_, timing, domain::SteadyTimePoint::clock::now()}))
        return false;
    track.checkpoint_->finalClock_ = clock.snapshot();
    track.positionMs_.store(track.checkpoint_->finalClock_.positionMs_);
    /* en: Playing may skip a copy if the owner is reading; paused output publishes its final sample before the ACK.
     * zh_CN: 播放中若拥有者正在读取可跳过一次发布；暂停输出须在回执前发布最终样本。 */
    std::unique_lock lock{track.clockMutex_, std::defer_lock};
    if (finalBeforePause)
        lock.lock();
    if (lock.owns_lock() || lock.try_lock())
        track.clockSample_ = track.checkpoint_->finalClock_;
    return true;
}

/* en: Only Audio touches the device. Apply the committed gain before start, and before resuming retained PCM.
 * zh_CN: 仅 Audio 域访问设备；在起播和继续保留 PCM 前应用已提交增益。 */
app::Status apply_gain(Track& track, audio::IAudioOutput& output)
{
    const auto gain = track.requestedGain_.load();
    if (gain == track.appliedGain_)
        return {};
    auto result = output.set_volume(gain);
    if (result)
        track.appliedGain_ = gain;
    return result;
}

app::Status service_control(Track& track, audio::IAudioOutput& output, const domain::OperationContext& current,
                            audio::AudioClock* clock = nullptr, std::uint64_t padding = 0)
{
    if (auto gain = apply_gain(track, output); !gain)
        return gain;
    if (track.control_.load() != Control::PauseRequested)
    {
        return {};
    }
    if (auto paused{output.pause()}; !paused)
    {
        return paused;
    }
    /* en: Keep the decoder and unwritten PCM on Audio while waiting for resume or cancellation.
 * zh_CN: 等待继续或取消时，解码器和未写入 PCM 均保留在 Audio 域。
 */
    if (clock && track.version_)
    {
        const auto timing{output.query_timing()};
        if (!timing)
            return std::unexpected{timing.error()};
        observe_position(track, *clock, *timing, padding, true);
    }
    track.control_.store(Control::Paused);
    while (track.control_.load() == Control::Paused)
    {
        if (auto active{current.check_active(domain::SteadyTimePoint::clock::now())}; !active)
        {
            return active;
        }
        if (const auto timing{output.query_timing()}; !timing)
        {
            return std::unexpected(timing.error());
        }
        std::this_thread::sleep_for(5ms);
    }
    if (auto active{current.check_active(domain::SteadyTimePoint::clock::now())}; !active)
    {
        return active;
    }
    if (auto gain = apply_gain(track, output); !gain)
        return gain;
    if (auto resumed{output.start()}; !resumed)
    {
        return resumed;
    }
    track.control_.store(Control::Resumed);
    return {};
}

app::Status finish_tail(Track& track, audio::IAudioOutput& output, audio::PcmFormat format,
                        const domain::OperationContext& current, audio::AudioClock& clock, std::uint64_t& padding)
{
    /* en: shortcut: append one second of silence until the backend can confirm hardware drain.
 * zh_CN: 追加一秒静音作为缓冲；回调消费不等于硬件排空，待后端提供真实排空后替换。
 */
    const std::array<std::byte, 8192> silence{};
    const auto                        stride{format.bytes_per_frame()};
    std::size_t                       remaining{format.sampleRate_};
    auto                              deadline{domain::SteadyTimePoint::clock::now() + 5s};
    while (auto active{current.check_active(domain::SteadyTimePoint::clock::now())})
    {
        const auto began{domain::SteadyTimePoint::clock::now()};
        if (auto ready{service_control(track, output, current, &clock, padding)}; !ready)
        {
            return ready;
        }
        const auto now{domain::SteadyTimePoint::clock::now()};
        if (auto stillActive{current.check_active(now)}; !stillActive)
        {
            return stillActive;
        }
        deadline += now - began;
        if (now >= deadline)
        {
            return failure(domain::ErrorCode::DeadlineExceeded, "local_playback.audio_tail_timeout",
                           current.operationId_);
        }
        if (remaining != 0)
        {
            const auto count{std::min(remaining, silence.size() / stride)};
            const auto written{output.submit_pcm({std::span{silence}.first(count * stride), count})};
            if (written.status_ != audio::WriteStatus::Ok && written.status_ != audio::WriteStatus::WouldBlock)
            {
                return failure(domain::ErrorCode::AudioDeviceUnavailable, "local_playback.audio_tail_rejected",
                               current.operationId_);
            }
            remaining -= written.acceptedFrames_;
            padding   += written.acceptedFrames_;
        }
        const auto timing{output.query_timing()};
        if (!timing)
        {
            return std::unexpected(timing.error());
        }
        const auto sampled{observe_position(track, clock, *timing, padding)};
        if (remaining == 0 && timing->queuedFrames_ == 0)
        {
            track.preciseDrain_ = sampled && timing->precise_;
            return {};
        }
        std::this_thread::sleep_for(5ms);
    }
    return current.check_active(domain::SteadyTimePoint::clock::now());
}

app::Status play_track(Track& track, audio::IByteStream& stream, audio::IAudioOutput& output, audio::PcmFormat format,
                       const domain::OperationContext& current, std::stop_token stop)
{
    const std::stop_callback cancel{stop, [&current] { current.cancellation_.cancel(); }};
    app::Status              played;
    try
    {
        played = apply_gain(track, output);
        if (played)
            played = output.start();
        if (played)
        {
            std::optional<audio::AudioClock> clock;
            const auto                       anchor{track.targetMs_.value_or(0)};
            auto                             nextSample{domain::SteadyTimePoint::min()};
            played = platform::ffmpeg::submit_local_flac(
                stream, output, format, current,
                [&] {
                    const auto now{domain::SteadyTimePoint::clock::now()};
                    clock.emplace(track.attempt_.session_, track.attempt_.generation_, format.sampleRate_, anchor, now);
                    static_cast<void>(clock->set_running(true, now));
                    app::PlaybackStartEvidence evidence{};
                    if (track.targetMs_)
                        evidence = app::SeekLanding{anchor, track.restoreRequest_};
                    track.checkpoint_.emplace(
                        app::PlaybackStarted{track.attempt_, now, anchor, track.source(), evidence}, clock->snapshot());
                    track.startReady_.store(true, std::memory_order_release);
                },
                [&]() -> app::Status {
                    const auto now{domain::SteadyTimePoint::clock::now()};
                    if (clock && now >= nextSample)
                    {
                        nextSample = now + 50ms;
                        const auto timing{output.query_timing()};
                        if (!timing)
                        {
                            return std::unexpected(timing.error());
                        }
                        observe_position(track, *clock, *timing);
                    }
                    return service_control(track, output, current, clock ? &*clock : nullptr);
                },
                {anchor, [&](auto ms) { track.durationMs_.store(ms); }});
            std::uint64_t padding{};
            if (played)
            {
                played = clock ? finish_tail(track, output, format, current, *clock, padding)
                               : service_control(track, output, current);
            }
            if (clock && !track.preciseDrain_)
            {
                if (const auto timing{output.query_timing()})
                {
                    observe_position(track, *clock, *timing, padding);
                }
            }
        }
    }
    catch (...)
    {
        played = failure(domain::ErrorCode::Internal, "local_playback.audio_task_failed", current.operationId_);
    }
    /* en: Stop before returning completion. If stop fails, close rather than leaving PCM queued.
 * zh_CN: 交付完成回执前先停止；若停止失败，关闭设备以免队列仍有 PCM。
 */
    try
    {
        auto stopped{output.stop()};
        if (stopped)
        {
            return played;
        }
    }
    catch (...)
    {
        /* en: Closing is also required when the backend throws during stop.
 * zh_CN: 后端在停止时抛出异常也必须关闭设备。
 */
    }
    output.close();
    track.stopError_ = domain::ErrorCode::AudioDeviceUnavailable;
    return failure(*track.stopError_, "local_playback.audio_stop_failed", current.operationId_);
}

} /* namespace */

class LocalPlaybackSession::Impl final : public app::PluginApplicationService
{
public:
    Impl(std::unique_ptr<LocalServices> services, std::unique_ptr<audio::IAudioOutput> output)
        : services_{*services}, root_{std::move(services), std::move(output)}
    {
        services_.attach_storage(root_);
    }

    app::Status start()
    {
        auto started{root_.start({.sampleRate_ = 48000})};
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
        workerState_ = app::PluginViewState::Enabled;
        scale_       = services_.startup_scale();
        return {};
    }

    const app::OpenAudioOutput* opened_audio_output() const noexcept
    {
        return closing_ || stopError_ ? nullptr : root_.opened_audio_output();
    }

    app::Status check_local_storage(std::move_only_function<void(app::Status) noexcept> completion)
    {
        if (!completion)
            return failure(domain::ErrorCode::InvalidArgument, "diagnostics.emptyCompletion");
        if (closing_ || !root_.accepts_commands() || !services_.persists_selection(LocalFileLifetime::UserSelection))
            return failure(domain::ErrorCode::InvalidState, "diagnostics.storageUnavailable");
        /* en: Reuse the connection-owning lane so the check cannot race a settings transaction on that connection.
           zh_CN: 在连接所属的执行域检查，避免与同一连接上的设置事务并发。 */
        return root_.post(
            app::WorkerDomain::Database, operation(domain::SteadyTimePoint::clock::now() + 5s),
            [this](const domain::OperationContext& context, std::stop_token stop) {
                return services_.database().health(context, stop);
            },
            [completion = std::move(completion)](domain::OperationId, app::Status result) mutable noexcept {
                completion(std::move(result));
            });
    }

    std::optional<int> font_scale() const
    {
        if (closing_)
            return std::nullopt;
        /* en: Storage may have loaded the scale before a later startup step failed or threw.
         * Keep that snapshot readable without opening command admission.
         * zh_CN: 后续启动步骤失败或抛出异常时，存储可能已读到字号。此快照仍可读取，但不开放命令准入。
         */
        const auto snapshot{scale_ ? scale_ : services_.startup_scale()};
        return snapshot ? std::optional{snapshot->percent_} : std::nullopt;
    }

    std::optional<domain::AppearancePreferences> appearance() const
    {
        if (closing_)
            return std::nullopt;
        const auto snapshot{scale_ ? scale_ : services_.startup_scale()};
        return snapshot ? std::optional{snapshot->appearance_} : std::nullopt;
    }

    app::Status set_font_scale(int percent, std::function<void(app::Status)> completion)
    {
        if (percent < 100 || percent > 200 || percent % 25 != 0)
            return failure(domain::ErrorCode::InvalidArgument, "settings.invalidScale");
        return post_appearance(
            [this, percent](std::int64_t revision) { return services_.database().set_font_scale(percent, revision); },
            std::move(completion));
    }

    app::Status set_appearance(domain::AppearancePreferences preferences, std::function<void(app::Status)> completion)
    {
        return post_appearance(
            [this, preferences](std::int64_t revision) {
                return services_.database().set_appearance(preferences, revision);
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

    std::optional<domain::TrackId> saved_track() const
    {
        const auto  item{player_.snapshot().currentItem_};
        const auto* saved{find_queue_item(item)};
        return !closing_ && saved ? std::optional{saved->track_} : std::nullopt;
    }

    app::Status load_current_lyrics(LyricsCompletion completion)
    {
        if (!completion)
            return failure(domain::ErrorCode::InvalidArgument, "lyrics.emptyCompletion");
        if (closing_ || !root_.accepts_commands() || local_source_state() != app::PluginViewState::Enabled)
            return failure(domain::ErrorCode::ProviderUnavailable, "lyrics.providerUnavailable");
        const auto  snapshot{player_.snapshot()};
        const auto* item{find_queue_item(snapshot.currentItem_)};
        if (!item || !item->selection_)
            return failure(domain::ErrorCode::NotFound, "lyrics.noSavedSource");
        auto context{operation(domain::SteadyTimePoint::clock::now() + 5s)};
        context.provider_ = domain::ProviderId{std::string{plugin::kOfficialLocalPluginId}};
        const auto& route{*item->selection_};
        const auto  asset{domain::Uuid::parse(route.stableId_)};
        if (route.provider_ != *context.provider_ || !asset || asset->to_string() != route.stableId_)
            return failure(domain::ErrorCode::NotFound, "lyrics.noSavedSource");
        auto reply{std::make_shared<std::optional<LocalLyricsDocument>>()};
        auto stale{failure(domain::ErrorCode::Cancelled, "lyrics.staleSource", context.operationId_).error()};
        auto posted{root_.post(
            app::WorkerDomain::Plugin, context,
            [this, reply, item = item->id_, track = item->track_, route, asset = domain::LocalAssetId{*asset}](
                const domain::OperationContext& request, std::stop_token stop) -> app::Status {
                const std::stop_callback cancel{stop, [&request] { request.cancellation_.cancel(); }};
                /* en: A UI snapshot is a hint; check the committed source before granting access on Plugin.
                   zh_CN: 界面快照仅作提示，Plugin 域先核对已提交来源，再签发访问引用。 */
                const auto queue{services_.read_queue(request)};
                if (!queue)
                    return std::unexpected(queue.error());
                if (queue->current_ != item || queue->selection_ != route)
                    return failure(domain::ErrorCode::Cancelled, "lyrics.staleSource", request.operationId_);
                if (auto ready{services_.ensure_provider(request)}; !ready)
                    return ready;
                const auto host{services_.make_track_host(LocalFileLifetime::UserSelection)};
                auto       ref{host->reissue_asset_ref(asset, request)};
                if (!ref)
                    return std::unexpected(std::move(ref.error()));
                std::optional<app::LyricsTimeline> timeline;
                auto                               loaded{services_.provider().get_lyrics(
                    request, [&](const domain::OperationContext& scoped) -> app::Status {
                        auto parsed{load_local_lyrics(*host, *ref, scoped, &services_.lyrics_cache())};
                        if (!parsed)
                            return std::unexpected(std::move(parsed.error()));
                        timeline.emplace(std::move(*parsed));
                        return {};
                    })};
                if (!loaded)
                {
                    /* en: Missing or malformed lyrics are ordinary host errors; a live Worker and its cache
                       remain usable. Only a closed transport invalidates this session's cache.
                       zh_CN: 歌词缺失或损坏是普通宿主错误；仍在运行的 Worker 及其缓存可继续使用。通道关闭才失效。 */
                    if (!services_.provider().channel_open())
                        services_.discard_failed_provider(loaded.error().code_);
                    return loaded;
                }
                auto offset{services_.lyrics_offset(track, request)};
                if (!offset)
                    return std::unexpected(std::move(offset.error()));
                reply->emplace(item, track, route.source_, std::move(*timeline), *offset);
                return {};
            },
            [this, reply, completion = std::move(completion), item = item->id_, route, stale = std::move(stale),
             generation  = snapshot.generation_,
             sourceEpoch = sourceEpoch_](domain::OperationId id, app::Status result) mutable noexcept {
                const auto  now{player_.snapshot()};
                const auto* current{find_queue_item(now.currentItem_)};
                if (closing_ || sourceEpoch != sourceEpoch_ || lyricsRequest_ != id || now.generation_ != generation ||
                    !current || current->id_ != item || current->selection_ != route)
                {
                    completion(std::unexpected(std::move(stale)));
                }
                else if (!result)
                    completion(std::unexpected(std::move(result.error())));
                else
                    completion(std::move(**reply));
            })};
        if (posted)
            lyricsRequest_ = context.operationId_;
        return posted;
    }

    app::Status set_current_lyrics_offset(LocalLyricsSelection expected, std::int32_t offsetMs,
                                          std::move_only_function<void(app::Status) noexcept> completion)
    {
        if (!completion || offsetMs < -domain::kMaxLyricsOffsetMs || offsetMs > domain::kMaxLyricsOffsetMs)
            return failure(domain::ErrorCode::InvalidArgument, "lyrics.offsetArgument");
        if (closing_ || !root_.accepts_commands() || local_source_state() != app::PluginViewState::Enabled)
            return failure(domain::ErrorCode::InvalidState, "lyrics.offsetUnavailable");
        if (lyrics_selection(player_.snapshot().currentItem_) != expected)
            return failure(domain::ErrorCode::Conflict, "lyrics.staleSource");
        /* en: The accepted edit belongs to the saved track, never to whatever is playing when Database runs.
           zh_CN: 已受理的编辑属于已保存的原曲目，不随 Database 执行时的播放项变化。 */
        return root_.post(
            app::WorkerDomain::Database, operation(domain::SteadyTimePoint::clock::now() + 5s),
            [this, track = expected.track_, offsetMs](const domain::OperationContext&, std::stop_token) {
                return services_.database().set_lyrics_offset(track, offsetMs);
            },
            [completion = std::move(completion)](domain::OperationId, app::Status status) mutable noexcept {
                completion(std::move(status));
            });
    }

    app::Status load_local_library(LibraryCompletion completion)
    {
        return post_library(&data::DatabaseService::load_local_library, std::move(completion));
    }

    app::Status set_local_favorite(domain::TrackId track, bool favorite, LibraryCompletion completion)
    {
        return post_library([=](data::DatabaseService& db) { return db.set_local_favorite(track, favorite); },
                            std::move(completion));
    }

    app::Status set_play_history_enabled(bool enabled, std::int64_t revision, LibraryCompletion completion)
    {
        if (!completion)
            return failure(domain::ErrorCode::InvalidArgument, "library.emptyCompletion");
        return post_library([=](data::DatabaseService& db) { return db.set_play_history_enabled(enabled, revision); },
                            [this, revision, completion = std::move(completion)](auto&& result) mutable noexcept {
                                if (result && scale_ && scale_->revision_ == revision)
                                    scale_->revision_ = result->settingsRevision_;
                                completion(std::move(result));
                            });
    }

    app::Status clear_play_history(LibraryCompletion completion)
    {
        return post_library(&data::DatabaseService::clear_play_history, std::move(completion));
    }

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
                if (enabled)
                {
                    return services_.ensure_provider(current);
                }
                auto disposal{current};
                disposal.deadline_ = domain::SteadyTimePoint::clock::now() + 5s;
                return services_.dispose_provider(disposal);
            },
            [this, enabled](domain::OperationId, app::Status result) noexcept {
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
                ++sourceEpoch_;
        }
        return posted;
    }

    app::Status open_file(std::filesystem::path path, std::string displayName, LocalFileLifetime lifetime,
                          std::optional<std::filesystem::path> lyrics)
    {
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
                player_.handle(app::LoadCommand{
                                                .item_            = {.queueItem_ = item.id_, .track_ = item.track_, .durationMs_ = std::nullopt},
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

    app::Status queue_file(std::filesystem::path path, std::string displayName, app::QueueInsertion insertion,
                           std::optional<std::filesystem::path> lyrics)
    {
        if (auto ready{queue_ready()}; !ready)
            return ready;
        if (insertion != app::QueueInsertion::Next && insertion != app::QueueInsertion::Append)
            return failure(domain::ErrorCode::InvalidArgument, "queue.invalidInsertMode");
        const auto mode{insertion == app::QueueInsertion::Next ? data::LocalQueueInsertMode::Next
                                                               : data::LocalQueueInsertMode::Append};
        auto       context{operation(domain::SteadyTimePoint::clock::now() + 5s)};
        context.provider_ = domain::ProviderId{std::string{plugin::kOfficialLocalPluginId}};
        auto       asset{std::make_shared<std::optional<domain::LocalAssetId>>()};
        const auto expected{queue_->revision_};
        auto       posted{root_.post(
            app::WorkerDomain::Plugin, context,
            [this, asset,
             selection = plugin::LocalFileSelection{std::move(path), std::move(displayName), std::move(lyrics)}](
                const domain::OperationContext& current, std::stop_token stop) -> app::Status {
                const std::stop_callback cancel{stop, [&current] { current.cancellation_.cancel(); }};
                if (auto ready{services_.ensure_provider(current)}; !ready)
                    return ready;
                auto host{services_.make_track_host(LocalFileLifetime::UserSelection)};
                auto grant{host->authorize(selection, current)};
                if (!grant)
                    return std::unexpected{std::move(grant.error())};
                auto imported{services_.provider().import_local(*host, grant->assetRef_, current)};
                if (!imported)
                {
                    services_.discard_failed_provider(imported.error().code_);
                    return std::unexpected{std::move(imported.error())};
                }
                asset->emplace(grant->asset_);
                return {};
            },
            [this, asset, expected, mode](domain::OperationId, app::Status status) noexcept {
                queueEditPending_ = false;
                if (!status)
                    queueError_ = std::move(status.error());
                if (!status || closing_)
                    return;
                try
                {
                    auto context{operation(domain::SteadyTimePoint::clock::now() + 5s)};
                    context.provider_ = domain::ProviderId{std::string{plugin::kOfficialLocalPluginId}};
                    const data::LocalQueueItem item{domain::QueueItemId{domain::Uuid::random_v4()},
                                                    domain::TrackId{domain::Uuid::random_v4()}};
                    auto                       inserted{write_queue(
                        context,
                        [this, item, asset = **asset, expected, mode](const domain::OperationContext& request) {
                            return services_.insert_selection(item, asset, domain::SourceId{asset.value()}, expected,
                                                              request, mode);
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

    std::vector<LocalQueueRowView> queue() const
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

    app::Status next()
    {
        if (auto ready{queue_ready()}; !ready)
            return ready;
        const auto item{player_.navigation_target()};
        return item ? select_queued(*item) : failure(domain::ErrorCode::InvalidState, "queue.noNext");
    }

    app::Status previous()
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
            return seek(0);
        const auto* item{find_queue_item(target)};
        if (!item)
            return failure(domain::ErrorCode::InvalidState, "queue.itemNotFound");
        return apply_queued_selection(*item, false);
    }

    app::Status play_queued(domain::QueueItemId item)
    {
        if (auto ready{queue_ready()}; !ready)
            return ready;
        return select_queued(item, true);
    }

    app::Status remove_queued(domain::QueueItemId id)
    {
        if (auto ready{queue_ready()}; !ready)
            return ready;
        if (!find_queue_item(id))
            return failure(domain::ErrorCode::InvalidArgument, "queue.itemNotFound");
        const auto target{player_.current_after_remove(id, queue_->current_)};
        return edit_selection(target, id, [this, id](const data::LocalQueueSnapshot&) {
            if (closing_)
                return;
            const bool wasCurrent{player_.snapshot().currentItem_ == id};
            auto       erased{player_.handle(app::RemoveQueueItemCommand{id})};
            if (!erased)
                queueError_ = std::move(erased.error().error_);
            else if (wasCurrent)
                handoff_queued();
        });
    }

    app::Status favorite_command(domain::TrackId track, bool play,
                                 std::optional<plugin::LocalFileSelection> replacement)
    {
        if (auto ready = queue_ready(); !ready)
            return ready;
        auto context      = operation(domain::SteadyTimePoint::clock::now() + 5s);
        context.provider_ = domain::ProviderId{std::string{plugin::kOfficialLocalPluginId}};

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
                if (auto ready = services_.ensure_provider(request); !ready)
                    return ready;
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
                auto imported = services_.provider().import_local(*host, *grant, request);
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
                    request.provider_  = domain::ProviderId{std::string{plugin::kOfficialLocalPluginId}};
                    auto inserted      = write_queue(
                        request,
                        [this, prepared, item, reselect, play, expected](const domain::OperationContext& current) {
                            if (reselect)
                                return services_.database().reselect_local_favorite(
                                    item.track_, *prepared->asset_, *current.provider_, expected, current);
                            return services_.database().insert_local_playback(
                                item, *prepared->asset_, *prepared->source_, *current.provider_, expected,
                                current.deadline_, current.cancellation_.observe(),
                                play ? data::LocalQueueInsertMode::PlayFavorite
                                     : data::LocalQueueInsertMode::AppendFavorite);
                        },
                        [this, item, play, reselect, generation, epoch](const data::LocalQueueSnapshot& committed) {
                            if (!play || reselect || closing_)
                                return;
                            const auto now     = player_.snapshot();
                            const bool stopped = now.state_ == app::PlaybackState::Stopped && now.userInitiated_ &&
                                                 now.generation_ != generation;
                            const bool allow   = epoch == sourceEpoch_ &&
                                                 local_source_state() == app::PluginViewState::Enabled && !stopError_ &&
                                                 !stopped;
                            const auto row{std::ranges::find(committed.items_, item.id_, &data::LocalQueueItem::id_)};
                            if (row == committed.items_.end())
                                return;
                            auto loaded{player_.handle(app::LoadCommand{playback_item(*row), allow})};
                            if (!loaded)
                                queueError_ = loaded.error().error_;
                            else
                                handoff_queued(&*row);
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

    app::Status update_options(domain::PlaybackOptionsPatch patch)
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

    app::Status play_restored(bool resumeSaved)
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

    app::Status pause()
    {
        const auto snapshot{player_.snapshot()};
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

    app::Status seek(std::uint32_t positionMs, std::optional<domain::QueueItemId> expectedItem = std::nullopt)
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
        const auto target{std::min(positionMs, track->durationMs_.load())};
        auto       sought{player_.handle(app::SeekCommand{target, before.currentItem_})};
        if (!sought)
            return std::unexpected{std::move(sought.error().error_)};
        if (sought->revision_ == before.revision_)
            return {};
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

    app::Status resume()
    {
        const auto snapshot{player_.snapshot()};
        if (closing_ || queueEditPending_ || snapshot.pendingPauseRequest_ ||
            local_source_state() != app::PluginViewState::Enabled)
            return failure(domain::ErrorCode::InvalidState, "local_playback.resume_unavailable");
        if (snapshot.state_ == app::PlaybackState::Idle || snapshot.state_ == app::PlaybackState::Stopped ||
            snapshot.state_ == app::PlaybackState::Failed)
        {
            const auto target{snapshot.currentItem_ ? snapshot.currentItem_ : player_.navigation_target()};
            return target ? play_queued(*target) : failure(domain::ErrorCode::InvalidState, "queue.itemNotFound");
        }
        if (snapshot.state_ != app::PlaybackState::Paused)
            return failure(domain::ErrorCode::InvalidState, "local_playback.resume_unavailable");
        if (!snapshot.session_)
        {
            if (snapshot.atConfirmedEnd_)
            {
                const auto resumed{player_.handle(app::ResumeCommand{})};
                if (!resumed)
                    return std::unexpected{resumed.error().error_};
                if (releasedTrack_ && releasedTrack_->queueRevision_)
                    save_terminal_checkpoint(app::PlaybackCheckpoint::capture(player_),
                                             *releasedTrack_->queueRevision_);
                releasedTrack_.reset();
                return {};
            }
            const auto* saved{find_queue_item(snapshot.currentItem_)};
            if (!saved)
                return failure(domain::ErrorCode::InvalidState, "local_playback.saved_item_unavailable");
            if (snapshot.positionMs_ && !track_)
                return play_restored(true);
            return apply_queued_selection(*saved, true);
        }
        if (!track_ || track_->control_.load() != Control::Paused || track_->attempt_.cancellation_.is_cancelled())
            return failure(domain::ErrorCode::InvalidState, "local_playback.resume_unavailable");
        track_->control_.store(Control::ResumeRequested);
        return {};
    }

    app::Status stop()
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

    LocalPlaybackSnapshot poll()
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
        const bool canEdit{queue_ && !stopError_ && local_source_state() == app::PluginViewState::Enabled &&
                           !queue_busy()};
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
        return view;
    }

    LocalPlaybackSnapshot playback_view()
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
                }
                return {.state_      = LocalPlaybackState::Paused,
                        .positionMs_ = track_->positionMs_,
                        .durationMs_ = track_->durationMs_};
            }
            if (control == Control::Resumed)
            {
                static_cast<void>(player_.handle(app::ResumeCommand{}));
                track_->control_.store(Control::Running);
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
                    .positionMs_ = snapshot.positionMs_,
                    .durationMs_ =
                        releasedTrack_ ? releasedTrack_->durationMs_.load() : snapshot.durationMs_.value_or(0)};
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

    app::Status shutdown()
    {
        closing_ = true;
        auto result{root_.shutdown()};
        /* en: A reentrant shutdown is rejected before admission closes; keep the running session usable.
           zh_CN: 重入关停会在关闭准入前被拒绝，仍在运行的会话必须保持可用。 */
        if (root_.accepts_commands())
            closing_ = false;
        return result && closingDisposeError_ ? std::unexpected(*closingDisposeError_) : result;
    }

private:
    static app::PlaybackItem playback_item(const data::LocalQueueItem& item)
    {
        return {.queueItem_ = item.id_, .track_ = item.track_, .durationMs_ = std::nullopt};
    }

    std::optional<LocalLyricsSelection> lyrics_selection(std::optional<domain::QueueItemId> item) const noexcept
    {
        const auto* saved{find_queue_item(item)};
        if (!saved || !saved->selection_ || saved->unavailable_)
            return std::nullopt;
        return LocalLyricsSelection{saved->id_, saved->track_, saved->selection_->source_};
    }

    const data::LocalQueueItem* find_queue_item(std::optional<domain::QueueItemId> id) const noexcept
    {
        if (!queue_ || !id)
            return nullptr;
        const auto row{std::ranges::find(queue_->items_, *id, &data::LocalQueueItem::id_)};
        return row == queue_->items_.end() ? nullptr : &*row;
    }

    void commit_queue(data::LocalQueueSnapshot snapshot)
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

    app::Status queue_ready() const
    {
        if (closing_ || !root_.accepts_commands() || !queue_ || stopError_)
            return failure(domain::ErrorCode::InvalidState, "queue.unavailable");
        if (local_source_state() != app::PluginViewState::Enabled)
            return failure(domain::ErrorCode::ProviderUnavailable, "local_playback.provider_unavailable");
        if (queue_busy())
            return failure(domain::ErrorCode::Busy, "queue.pending");
        return {};
    }

    bool queue_busy() const noexcept
    {
        return queueEditPending_ || pendingFile_ || pendingQueued_ || pendingSeek_ ||
               (track_ && (track_->newItem_ || track_->savingItem_));
    }

    bool can_refresh_queue(const data::LocalQueueSnapshot& fresh) const
    {
        /* en: Refresh order on conflict, but never replace a live selection whose identity changed externally.
         * zh_CN: 冲突时刷新顺序，但不能替换被外部改写身份的活动选曲。 */
        if (fresh.current_ != queue_->current_)
            return false;
        const auto* before{find_queue_item(fresh.current_)};
        const auto  after{std::ranges::find(fresh.items_, fresh.current_, &data::LocalQueueItem::id_)};
        return !before || (after != fresh.items_.end() && *before == *after && before->selection_ == after->selection_);
    }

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

    app::Status select_queued(domain::QueueItemId id, bool play = false)
    {
        const auto* item{find_queue_item(id)};
        if (!item)
            return failure(domain::ErrorCode::InvalidArgument, "queue.itemNotFound");
        const auto generation{player_.snapshot().generation_};
        return edit_selection(
            id, std::nullopt,
            [this, id, play, generation, sourceEpoch = sourceEpoch_](const data::LocalQueueSnapshot&) {
                if (closing_)
                    return;
                const auto now{player_.snapshot()};
                const bool stopped{now.state_ == app::PlaybackState::Stopped && now.userInitiated_ &&
                                   now.generation_ != generation};
                const bool allowPlay{sourceEpoch_ == sourceEpoch &&
                                     local_source_state() == app::PluginViewState::Enabled && !stopError_};
                auto       selected{player_.select_queued_item(id, play && !stopped && allowPlay)};
                if (!selected)
                    queueError_ = std::move(selected.error().error_);
                else
                    handoff_queued();
            });
    }

    app::Status apply_queued_selection(const data::LocalQueueItem& item, bool play)
    {
        auto selected{player_.select_queued_item(item.id_, play)};
        if (!selected)
            return std::unexpected{std::move(selected.error().error_)};
        handoff_queued();
        launch_pending_queued();
        return {};
    }

    void handoff_queued(const data::LocalQueueItem* committedItem = nullptr)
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

    void launch_pending_queued()
    {
        if (track_ || !pendingQueued_)
            return;
        const auto item{std::exchange(pendingQueued_, std::nullopt)};
        if (local_source_state() != app::PluginViewState::Enabled || stopError_)
            static_cast<void>(player_.handle(app::StopCommand{}));
        else
            static_cast<void>(start_queued(*item));
    }

    app::Status start_queued(const data::LocalQueueItem& item, bool resumeSaved = false, bool sealFromStart = true)
    {
        return submit(std::make_shared<Track>(player_.event_context(),
                                              services_.make_track_host(LocalFileLifetime::UserSelection), item.id_),
                      std::nullopt, item, resumeSaved, sealFromStart);
    }

    app::Status restart_track(std::shared_ptr<Track> track, std::uint32_t target)
    {
        track->host_->release_operation_refs(*track->attempt_.operation_);
        const auto deadline{track->attempt_.deadline_};
        track->attempt_           = player_.event_context();
        track->attempt_.deadline_ = deadline;
        track->targetMs_          = target;
        track->restoreRequest_.reset();
        track->positionMs_ = target;
        track->startReady_ = false;
        track->checkpoint_.reset();
        track->preciseDrain_ = false;
        track->clockSample_.reset();
        track->nextWrite_ = domain::SteadyTimePoint::max();
        track->lastQueuedPosition_.reset();
        track->stream_.reset();
        track->control_ =
            player_.snapshot().intent_ == app::PlaybackIntent::Pause ? Control::PauseRequested : Control::Running;
        return submit(std::move(track), std::nullopt);
    }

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

    void publish_start()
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

    void arm_checkpoints(Track& track) noexcept
    {
        if (track.can_checkpoint())
            track.nextWrite_ = domain::SteadyTimePoint::clock::now() +
                               (track.targetMs_ && !track.restoreRequest_ ? 0s : kCheckpointInterval);
    }

    void save_new_item(const std::shared_ptr<Track>& track, const NewQueueItem& selection)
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
                 reply](const domain::OperationContext& current, std::stop_token stop) -> app::Status {
                    const std::stop_callback cancel{stop, [&current] { current.cancellation_.cancel(); }};
                    auto saved{services_.insert_selection(selection.item_, asset, source, selection.expectedRevision_,
                                                          current, data::LocalQueueInsertMode::PlayNow)};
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

    static std::optional<audio::AudioClockSnapshot> take_clock_sample(Track& track)
    {
        const std::scoped_lock lock{track.clockMutex_};
        return std::exchange(track.clockSample_, std::nullopt);
    }

    bool accept_checkpoint_clock(const Track& track, const std::optional<audio::AudioClockSnapshot>& sample)
    {
        const auto observed{sample ? player_.handle(app::PlaybackClockUpdated{track.attempt_, *sample})
                                   : app::PlayerResult{player_.snapshot()}};
        return observed && observed->state_ != app::PlaybackState::Failed;
    }

    app::Status queue_checkpoint(const app::PlaybackCheckpoint& playback, domain::AggregateRevision revision,
                                 const domain::OperationContext& context, app::DomainCompletion completion)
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

    void save_terminal_checkpoint(const app::PlaybackCheckpoint& playback, domain::AggregateRevision revision) noexcept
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

    void save_running_checkpoint()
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
        const auto queuedWrite{queue_checkpoint(playback, *track.queueRevision_, context,
                                                [this, generation = track.attempt_.generation_,
                                                 position](domain::OperationId, app::Status status) noexcept {
                                                    if (!status && track_ &&
                                                        track_->attempt_.generation_ == generation &&
                                                        track_->lastQueuedPosition_ == position)
                                                        track_->lastQueuedPosition_.reset();
                                                })};
        if (queuedWrite)
            track.lastQueuedPosition_ = position;
    }

    app::Status submit(std::shared_ptr<Track> track, std::optional<plugin::LocalFileSelection> selection,
                       std::optional<core::data::LocalQueueItem> restored = std::nullopt, bool resumeSaved = false,
                       bool sealFromStart = true)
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
                    return std::move(grant->assetRef_);
                }();
                if (!reference)
                {
                    return std::unexpected(std::move(reference.error()));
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
                            audio::IAudioOutput& output, audio::PcmFormat format,
                            const domain::OperationContext& current, std::stop_token stop) {
                            return play_track(*track, *stream, output, format, current, stop);
                        },
                        [this, track](domain::OperationId, app::Status result) noexcept {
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

    void complete_track(const std::shared_ptr<Track>& completed)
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

    void finish(Track& track, app::Status result) noexcept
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
                const app::PlaybackFailure cancelled{.error_      = std::move(result.error()),
                                                     .checkpoint_ = track.checkpoint_};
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

    std::optional<domain::ServiceError>          closingDisposeError_{};
    app::PluginViewState                         workerState_{app::PluginViewState::Unavailable};
    LocalServices&                               services_;
    app::CompositionRoot                         root_;
    app::PlayerService                           player_;
    std::shared_ptr<Track>                       track_;
    std::optional<domain::ErrorCode>             stopError_{};
    std::optional<std::uint32_t>                 pendingSeek_{};
    std::optional<plugin::LocalFileSelection>    pendingFile_{};
    std::optional<core::data::FontScaleSnapshot> scale_;
    std::optional<data::LocalQueueSnapshot>      queue_;
    std::optional<domain::ServiceError>          queueError_;
    std::optional<data::LocalQueueItem>          pendingQueued_;
    std::shared_ptr<Track>                       releasedTrack_;
    bool                                         queueEditPending_{};
    std::uint64_t                                sourceEpoch_{};
    std::optional<domain::OperationId>           lyricsRequest_;
    bool                                         savingScale_{};
    bool                                         finished_{};
    bool                                         closing_{};
};

LocalPlaybackSession::LocalPlaybackSession(std::filesystem::path worker, std::vector<std::byte> archive,
                                           std::optional<plugin::Ed25519PublicKey> key,
                                           std::unique_ptr<audio::IAudioOutput>    output,
                                           std::filesystem::path                   dataDirectory)
    : impl_{std::make_unique<Impl>(
          std::make_unique<LocalServices>(std::move(worker), std::move(archive), key, std::move(dataDirectory)),
          std::move(output))}
{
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

app::Status LocalPlaybackSession::start()
{
    return impl_->start();
}

const app::OpenAudioOutput* LocalPlaybackSession::opened_audio_output() const noexcept
{
    return impl_->opened_audio_output();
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
                                            LocalFileLifetime lifetime, std::optional<std::filesystem::path> lyrics)
{
    return impl_->open_file(std::move(path), std::move(displayName), lifetime, std::move(lyrics));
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

app::Status LocalPlaybackSession::resume()
{
    return impl_->resume();
}

app::Status LocalPlaybackSession::stop()
{
    return impl_->stop();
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
