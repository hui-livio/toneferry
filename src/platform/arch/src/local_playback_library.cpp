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
const app::OpenAudioOutput* LocalPlaybackSession::Impl::opened_audio_output() const noexcept
{
    return closing_ || stopError_ ? nullptr : root_.opened_audio_output();
}

app::Status
LocalPlaybackSession::Impl::check_local_storage(std::move_only_function<void(app::Status) noexcept> completion)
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

std::optional<int> LocalPlaybackSession::Impl::font_scale() const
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

std::optional<domain::AppearancePreferences> LocalPlaybackSession::Impl::appearance() const
{
    if (closing_)
        return std::nullopt;
    const auto snapshot{scale_ ? scale_ : services_.startup_scale()};
    return snapshot ? std::optional{snapshot->appearance_} : std::nullopt;
}

app::Status LocalPlaybackSession::Impl::set_font_scale(int percent, std::function<void(app::Status)> completion)
{
    if (percent < 100 || percent > 200 || percent % 25 != 0)
        return failure(domain::ErrorCode::InvalidArgument, "settings.invalidScale");
    return post_appearance(
        [this, percent](std::int64_t revision) { return services_.database().set_font_scale(percent, revision); },
        std::move(completion));
}

app::Status LocalPlaybackSession::Impl::set_appearance(domain::AppearancePreferences    preferences,
                                                       std::function<void(app::Status)> completion)
{
    return post_appearance(
        [this, preferences](std::int64_t revision) {
            return services_.database().set_appearance(preferences, revision);
        },
        std::move(completion));
}

std::optional<domain::TrackId> LocalPlaybackSession::Impl::saved_track() const
{
    const auto  item{player_.snapshot().currentItem_};
    const auto* saved{find_queue_item(item)};
    return !closing_ && saved ? std::optional{saved->track_} : std::nullopt;
}

app::Status LocalPlaybackSession::Impl::load_current_lyrics(LyricsCompletion completion)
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
    context.provider_ = services_.local_provider_id();
    const auto& route{*item->selection_};
    const auto  asset{domain::Uuid::parse(route.stableId_)};
    if (route.provider_ != *context.provider_ || !asset || asset->to_string() != route.stableId_)
        return failure(domain::ErrorCode::NotFound, "lyrics.noSavedSource");

    struct LyricsReply
    {
        plugin::ProviderGeneration         generation_;
        std::optional<LocalLyricsDocument> document_;
    };

    auto reply{std::make_shared<LyricsReply>()};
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
            auto selectedProvider{services_.local_provider_for(request, plugin::ProviderCapability::Lyrics)};
            if (!selectedProvider)
                return std::unexpected{std::move(selectedProvider.error())};
            const auto host{services_.make_track_host(LocalFileLifetime::UserSelection)};
            auto       ref{host->reissue_asset_ref(asset, request)};
            if (!ref)
                return std::unexpected(std::move(ref.error()));
            std::optional<app::LyricsTimeline> timeline;
            auto                               loaded{selectedProvider->session_.get_lyrics(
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
                if (!selectedProvider->session_.channel_open())
                    services_.discard_failed_provider(loaded.error().code_);
                return loaded;
            }
            auto offset{services_.lyrics_offset(track, request)};
            if (!offset)
                return std::unexpected(std::move(offset.error()));
            reply->generation_ = selectedProvider->generation_;
            reply->document_.emplace(item, track, route.source_, std::move(*timeline), *offset);
            return {};
        },
        [this, reply, completion = std::move(completion), item = item->id_, route, stale = std::move(stale),
         generation  = snapshot.generation_,
         sourceEpoch = sourceEpoch_](domain::OperationId id, app::Status result) mutable noexcept {
            const auto  now{player_.snapshot()};
            const auto* current{find_queue_item(now.currentItem_)};
            if (closing_ || sourceEpoch != sourceEpoch_ || lyricsRequest_ != id || now.generation_ != generation ||
                !current || current->id_ != item || current->selection_ != route ||
                (result && !reply->generation_.active()))
            {
                completion(std::unexpected(std::move(stale)));
            }
            else if (!result)
                completion(std::unexpected(std::move(result.error())));
            else
                completion(std::move(*reply->document_));
        })};
    if (posted)
        lyricsRequest_ = context.operationId_;
    return posted;
}

app::Status
LocalPlaybackSession::Impl::set_current_lyrics_offset(LocalLyricsSelection expected, std::int32_t offsetMs,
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

app::Status LocalPlaybackSession::Impl::load_local_library(LibraryCompletion completion)
{
    return post_library(
        [](data::DatabaseService& db) { return db.load_local_library(data::RecentPlayView::DistinctTracks); },
        std::move(completion));
}

app::Status LocalPlaybackSession::Impl::set_local_favorite(domain::TrackId track, bool favorite,
                                                           LibraryCompletion completion)
{
    return post_library(
        [=](data::DatabaseService& db) {
            return db.set_local_favorite(track, favorite, data::RecentPlayView::DistinctTracks);
        },
        std::move(completion));
}

app::Status LocalPlaybackSession::Impl::set_play_history_enabled(bool enabled, std::int64_t revision,
                                                                 LibraryCompletion completion)
{
    if (!completion)
        return failure(domain::ErrorCode::InvalidArgument, "library.emptyCompletion");
    return post_library(
        [=](data::DatabaseService& db) {
            return db.set_play_history_enabled(enabled, revision, data::RecentPlayView::DistinctTracks);
        },
        [this, revision, completion = std::move(completion)](auto&& result) mutable noexcept {
            if (result && scale_ && scale_->revision_ == revision)
                scale_->revision_ = result->settingsRevision_;
            completion(std::move(result));
        });
}

app::Status LocalPlaybackSession::Impl::clear_play_history(LibraryCompletion completion)
{
    return post_library(&data::DatabaseService::clear_play_history, std::move(completion));
}

} /* namespace tone_ferry::platform::arch */
