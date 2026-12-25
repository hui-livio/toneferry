module ToneFerry.Platform.Arch.LocalPlaybackSession:Services;

import :Api;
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
namespace playback_detail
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

domain::Result<data::LocalTrackMetadata> import_metadata(plugin::LocalMediaHost& host, const plugin::AssetRef& ref,
                                                         const domain::OperationContext& context)
{
    data::LocalTrackMetadata metadata;
    auto                     inspected{host.inspect_metadata(ref, context, [&](audio::IByteStream& stream) {
        /* en: Missing or unreadable tags never determine playability. The queue uses the authorized
         * display name as fallback. Cancellation and authorization failures still invalidate the import.
         * zh_CN: 标签缺失或无法解析不决定能否播放，队列回退到授权显示名。取消和授权失效仍中止导入。 */
        if (auto tags{ffmpeg::read_local_flac_metadata(stream, context)})
        {
            metadata.title_   = std::move(tags->title_);
            metadata.artists_ = std::move(tags->artists_);
            metadata.album_   = std::move(tags->album_);
        }
    })};
    if (!inspected)
        return std::unexpected(std::move(inspected.error()));
    return metadata;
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
                  std::optional<plugin::Ed25519PublicKey> key, std::filesystem::path dataDirectory,
                  LocalPlaybackSession::ArchiveLoader archiveLoader)
        : dataDirectory_{std::move(dataDirectory)}, worker_{std::move(worker)}, archive_{std::move(archive)}, key_{key},
          archiveLoader_{std::move(archiveLoader)}
    {
    }

    void attach_storage(app::CompositionRoot& root)
    {
        if (dataDirectory_.empty())
            return;
        const auto post{
            [&root](const domain::OperationContext& context, app::DomainWork work, app::DomainCompletion completion) {
                return root.post_database_reply(context, std::move(work), std::move(completion));
            }};
        saveActivation_ = [this, post](bool enabled, const domain::OperationContext& context) {
            return detail::on_database(post, context, [this, enabled] { return persist_activation(enabled); });
        };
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

    std::unique_ptr<plugin::LocalMediaHost> make_track_host(LocalFileLifetime lifetime, bool requireFlac = false) const
    {
        return persists_selection(lifetime) ? make_local_file_host(assetStore_, requireFlac) : make_local_file_host();
    }

    bool persists_selection(LocalFileLifetime lifetime) const noexcept
    {
        return lifetime == LocalFileLifetime::UserSelection && !dataDirectory_.empty();
    }

    bool starts_disabled() const noexcept
    {
        return startupActivation_ && !startupActivation_->enabled_;
    }

    app::Status start_plugin_worker() override
    {
        callsEnabled_ = !starts_disabled();
        return starts_disabled() ? app::Status{}
                                 : create_provider(operation(domain::SteadyTimePoint::clock::now() + 5s), false);
    }

    void set_disable_pending(bool pending) noexcept
    {
        /* en: Only the owner updates the final-save flag. Database consumes it after admission closes
         * and all callbacks drain. The Plugin lane observes the admission gate independently.
         * zh_CN: 只有拥有者更新末次保存标记。准入关闭且回执排空后 Database 才读取，
         * Plugin 域单独观察准入开关。 */
        finalDisable_ = pending;
        if (pending)
            callsEnabled_ = false;
    }

    [[nodiscard]] const domain::ProviderId& local_provider_id() const noexcept
    {
        return localProvider_;
    }

    [[nodiscard]] domain::Result<plugin::ProviderSelection>
    select_provider(const domain::OperationContext& context, plugin::ProviderCapability capability,
                    const plugin::ProviderGeneration* expected = nullptr)
    {
        /* en: A previously queued lyrics, queue or playback task must not recreate a disabled Worker.
         * Only an explicit enable can reopen admission after a successful verification and commit.
         * zh_CN: 已排队的歌词、队列或播放任务不能重建停用的 Worker。仅显式启用并验签、提交成功后才重新准入。 */
        if (!callsEnabled_)
            return std::unexpected{
                failure(domain::ErrorCode::ProviderUnavailable, "local_playback.provider_unavailable").error()};
        if (!expected && context.provider_ == localProvider_ && !providers_.contains(localProvider_))
        {
            if (auto ready{create_provider(context, false)}; !ready)
                return std::unexpected{std::move(ready.error())};
        }
        return providers_.select(context, capability, expected);
    }

    struct LocalSelection
    {
        quickjs::LocalProviderSession& session_;
        plugin::ProviderGeneration     generation_;
    };

    [[nodiscard]] domain::Result<LocalSelection>
    local_provider_for(const domain::OperationContext& context, plugin::ProviderCapability capability,
                       const plugin::ProviderGeneration* expected = nullptr)
    {
        auto selected{select_provider(context, capability, expected)};
        if (!selected)
            return std::unexpected{std::move(selected.error())};
        /* en: A generic playback capability never grants access to local asset references.
           zh_CN: 通用播放能力不授予本地资产引用的访问权。 */
        if (auto* local{dynamic_cast<quickjs::LocalProviderSession*>(&selected->session_)})
            return LocalSelection{*local, selected->generation_};
        return std::unexpected{
            failure(domain::ErrorCode::Forbidden, "plugin.runtime_provider_scope_mismatch", context.operationId_)
                .error()};
    }

    app::Status change_provider(bool enabled, const domain::OperationContext& context)
    {
        if (enabled)
            return create_provider(context, true);
        auto disposal{context};
        disposal.deadline_ = domain::SteadyTimePoint::clock::now() + 5s;
        auto disposed{dispose_provider(disposal)};
        /* en: A broken dispose does not undo the user's stop. The context is gone in either case.
         * zh_CN: 释放失败不撤销用户的停用意图。无论释放结果如何，原上下文均已销毁。 */
        if (saveActivation_ && !context.cancellation_.is_cancelled())
        {
            disposal.deadline_ = domain::SteadyTimePoint::clock::now() + 5s;
            auto saved{saveActivation_(false, disposal)};
            if (disposed && !saved && !context.cancellation_.is_cancelled())
                return saved;
        }
        return disposed;
    }

    app::Status stop_plugin_worker(domain::SteadyTimePoint deadline) override
    {
        return dispose_provider(operation(deadline));
    }

    app::Status dispose_provider(const domain::OperationContext& context)
    {
        lyricsCache_.clear();
        const auto provider{providers_.remove(localProvider_)};
        return provider ? provider->shutdown(context) : app::Status{};
    }

    app::Status resolve_output(audio::DeviceSelection& route) override
    {
        if (!database_ || route.mode_ != audio::DeviceRouteMode::FollowSystemDefault)
            return {};
        auto saved{database_->load_output_device()};
        if (!saved)
            return std::unexpected{std::move(saved.error())};
        if (!saved->empty())
            route = {audio::DeviceRouteMode::Fixed, std::move(*saved)};
        fixedRoute_ = route.mode_ == audio::DeviceRouteMode::Fixed;
        return {};
    }

    bool fixedRoute_{};

    const std::filesystem::path& preferences_path() const noexcept
    {
        return dataDirectory_;
    }

    app::Status open_storage() override
    {
        if (dataDirectory_.empty())
            return {};
        auto opened{core::data::DatabaseService::open(dataDirectory_)};
        if (!opened)
            return std::unexpected{std::move(opened.error())};
        database_ = std::move(*opened);
        auto activation{database_->load_plugin_activation(localPlugin_)};
        if (!activation)
            return std::unexpected{std::move(activation.error())};
        startupActivation_ = std::move(*activation);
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
        /* en: Quiescing closes normal Database admission. Complete a still-pending disable only after
         * plugin shutdown; the idempotent write also covers a commit whose receipt was lost.
         * zh_CN: 关停收口后 Database 不再接受普通写入。待插件关停后补交未完成的停用，
         * 幂等写入也涵盖已提交但回执丢失的情形。 */
        if (database_ && finalDisable_)
            result = persist_activation(false);
        if (database_ && finalQueueRevision_ && checkpoint.item_ && checkpoint.track_)
        {
            auto saved{write_checkpoint({*checkpoint.item_, *checkpoint.track_}, *finalQueueRevision_,
                                        checkpoint.position_, deadline)};
            if (result)
                result = std::move(saved);
        }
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

    domain::Result<data::LocalQueueSnapshot>
    insert_selection(const data::LocalQueueItem& item, domain::LocalAssetId asset, domain::SourceId source,
                     domain::AggregateRevision revision, const domain::OperationContext& context,
                     data::LocalQueueInsertMode mode, std::span<const domain::LocalAssetId> following,
                     std::span<const data::LocalTrackMetadata> metadata)
    {
        return database_->insert_local_playback(item, asset, source, *context.provider_, revision, context.deadline_,
                                                context.cancellation_.observe(), mode, following, metadata);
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
            static_cast<void>(providers_.remove(localProvider_));
        }
    }

    LocalLyricsCache& lyrics_cache() noexcept
    {
        return lyricsCache_;
    }

private:
    app::Status persist_activation(bool enabled)
    {
        if (!key_)
            return failure(domain::ErrorCode::Forbidden, "local_playback.local_provider_unconfigured");
        return database_->set_plugin_activation(localPlugin_, {*key_, enabled});
    }

    app::Status create_provider(const domain::OperationContext& context, bool explicitEnable)
    {
        if (!key_ || (startupActivation_ && startupActivation_->pinnedKey_ != *key_))
            return failure(domain::ErrorCode::Forbidden, "local_playback.local_provider_unconfigured");
        /* en: Reload the installed version on every Worker creation. Never fall back to old bytes after
         * a failed reload. Worker startup independently verifies the official signature before running JS.
         * zh_CN: 每次创建 Worker 都重新读取安装版本，失败时不回退旧字节。Worker 在执行 JS 前独立验签。 */
        std::vector<std::byte> loaded;
        if (archiveLoader_)
        {
            auto bytes{archiveLoader_()};
            if (!bytes)
                return failure(domain::ErrorCode::Forbidden, "local_playback.local_provider_unconfigured");
            loaded = std::move(*bytes);
        }
        const auto& archive{archiveLoader_ ? loaded : archive_};
        if (archive.empty())
            return failure(domain::ErrorCode::Forbidden, "local_playback.local_provider_unconfigured");
        auto session{
            quickjs::LocalProviderSession::start(worker_, archive, key_, context, {}, storageReader_, storageWriter_)};
        if (!session)
            return std::unexpected(std::move(session.error()));
        if (providers_.contains((*session)->provider_id()))
            return failure(domain::ErrorCode::Conflict, "plugin.provider_already_active");
        if (explicitEnable)
        {
            /* en: Until the write is acknowledged the verified Worker belongs only to this scope.
             * A failed write releases it on Plugin and leaves regular calls blocked.
             * zh_CN: 写入得到确认前，已验签的 Worker 仅属于当前作用域。写入失败时在 Plugin 域释放，
             * 保持普通调用关闭。 */
            if (saveActivation_)
                if (auto saved{saveActivation_(true, context)}; !saved)
                    return saved;
        }
        auto registered{providers_.activate(std::move(*session))};
        if (registered && explicitEnable)
            callsEnabled_ = true;
        return registered;
    }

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
    std::optional<domain::AggregateRevision> finalQueueRevision_{};
    std::optional<domain::OperationId>       finalWrite_{};
    std::vector<LocalPlayStart>              pendingHistory_;
    std::filesystem::path                    worker_;
    std::vector<std::byte>                   archive_;
    std::optional<plugin::Ed25519PublicKey>  key_;
    plugin::ProviderRegistry                 providers_;
    const domain::ProviderId                 localProvider_{std::string{plugin::kOfficialLocalPluginId}};
    LocalLyricsCache                         lyricsCache_;
    const domain::PluginId                   localPlugin_{localProvider_.value()};
    std::optional<data::PluginActivation>    startupActivation_;
    std::function<app::Status(bool, const domain::OperationContext&)> saveActivation_;
    LocalPlaybackSession::ArchiveLoader                               archiveLoader_;
    std::atomic<bool>                                                 callsEnabled_{};
    bool                                                              finalDisable_{};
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
    std::vector<std::filesystem::path>       followingFiles_;
    std::vector<domain::LocalAssetId>        followingAssets_;
    std::vector<data::LocalTrackMetadata>    metadata_;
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
    bool                                     interrupted_{};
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
    /* en: Owner only. A deferred resume belongs to exactly one retained pause on this attempt.
     * zh_CN: 仅会话拥有者访问。延迟恢复只对本次尝试的一次保留管线暂停有效。 */
    std::optional<app::PauseRequestId>  resumeAfterPause_;
    bool                                pauseAfterResume_{};
    bool                                savingItem_{};
    bool                                historyObserved_{};
    std::optional<domain::ServiceError> itemSaveError_{};
    std::optional<app::Status>          deferredAudio_{};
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
    track.interrupted_ = !played && played.error().code_ == domain::ErrorCode::AudioDeviceUnavailable;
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

} /* namespace playback_detail */

} /* namespace tone_ferry::platform::arch */
