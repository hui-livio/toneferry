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
app::Status LocalPlaybackSession::search_local(std::string query, bool append, SearchCompletion completion)
{
    return impl_->search_local(std::move(query), append, std::move(completion));
}

void LocalPlaybackSession::cancel_local_search() noexcept
{
    impl_->cancel_local_search();
}

app::Status LocalPlaybackSession::play_search_result(std::string_view key)
{
    return impl_->play_search_result(key);
}

void LocalPlaybackSession::Impl::cancel_local_search() noexcept
{
    if (searchRequest_)
        searchRequest_->cancellation_.cancel();
    searchRequest_.reset();
    searchQuery_.clear();
    searchGeneration_ = {};
    nextSearch_.reset();
    searchResults_.clear();
}

app::Status LocalPlaybackSession::Impl::search_local(std::string query, bool append, SearchCompletion completion)
{
    if (!append)
        cancel_local_search();
    if (!completion || query.find_first_not_of(" \t\r\n") == query.npos || query.contains('\0') ||
        (append && (query != searchQuery_ || !nextSearch_ || searchRequest_ || !searchGeneration_.active())))
        return failure(domain::ErrorCode::InvalidArgument, "search.invalidRequest");
    if (closing_ || !root_.accepts_commands() || !queue_ || local_source_state() != app::PluginViewState::Enabled)
        return failure(domain::ErrorCode::ProviderUnavailable, "search.unavailable");

    struct Reply
    {
        plugin::ProviderGeneration          generation_;
        LocalSearchPage                     page_;
        decltype(searchResults_)            keys_;
        std::optional<domain::LocalAssetId> next_;
        bool                                received_{};
    };

    auto reply{std::make_shared<Reply>()};
    auto context{operation(domain::SteadyTimePoint::clock::now() + 5s)};
    context.provider_ = services_.local_provider_id();
    auto stale{failure(domain::ErrorCode::Cancelled, "search.cancelled", context.operationId_).error()};
    auto posted{root_.post(
        app::WorkerDomain::Plugin, context,
        [this, reply, query, after = nextSearch_,
         generation = searchGeneration_](const domain::OperationContext& request, std::stop_token stop) -> app::Status {
            const std::stop_callback cancel{stop, [&request] { request.cancellation_.cancel(); }};
            auto                     selectedProvider{
                services_.select_provider(request, plugin::ProviderCapability::Search, after ? &generation : nullptr)};
            if (!selectedProvider)
                return std::unexpected{std::move(selectedProvider.error())};
            reply->generation_ = selectedProvider->generation_;
            /* en: The JS call authorizes one host-bound page. The query, cursor and rows never cross IPC.
             * zh_CN: JS 调用仅触发宿主绑定的一页读取，关键词、游标与结果均不跨进程。 */
            auto loaded{
                selectedProvider->session_.search(request, [&](const domain::OperationContext& scoped) -> app::Status {
                    const auto post{[this](const domain::OperationContext& current, app::DomainWork work,
                                           app::DomainCompletion done) {
                        return root_.post_database_reply(current, std::move(work), std::move(done));
                    }};
                    auto       page{detail::on_database(post, scoped, [this, query, after, scoped] {
                        constexpr std::uint32_t kPageSize{20};
                        return services_.database().search_local_sources(query, kPageSize, scoped, after);
                    })};
                    if (!page)
                        return std::unexpected(std::move(page.error()));
                    for (auto& item : page->items_)
                    {
                        auto key{"s:" + domain::Uuid::random_v4().to_string()};
                        reply->keys_.emplace(key, item.stableId_);
                        reply->page_.rows_.emplace_back(std::move(key), std::move(item.title_),
                                                        std::move(item.artists_), std::move(item.album_));
                    }
                    reply->next_       = page->next_;
                    reply->page_.more_ = page->next_.has_value();
                    reply->received_   = true;
                    return {};
                })};
            if (!loaded && !selectedProvider->session_.channel_open())
                services_.discard_failed_provider(loaded.error().code_);
            if (loaded && !reply->received_)
                return failure(domain::ErrorCode::InvalidState, "search.missingReceipt");
            return loaded;
        },
        [this, reply, completion = std::move(completion),
         stale = std::move(stale)](domain::OperationId id, app::Status result) mutable noexcept {
            /* en: Revoked and superseded operations must never republish stale keys or advance the active cursor.
             * zh_CN: 已取消或被替代的操作不能重新发布过期键或推进当前游标。 */
            if (closing_ || !searchRequest_ || searchRequest_->operationId_ != id)
            {
                completion(std::unexpected(std::move(stale)));
                return;
            }
            searchRequest_.reset();
            if (!result)
            {
                completion(std::unexpected(std::move(result.error())));
                return;
            }
            /* en: A failed exchange may have retired this worker before the owner drains the page.
               zh_CN: 拥有者接收页面前，其他失败调用可能已经移除该 Worker。 */
            if (!reply->generation_.active())
            {
                completion(std::unexpected(std::move(stale)));
                return;
            }
            searchGeneration_ = reply->generation_;
            nextSearch_       = reply->next_;
            searchResults_.merge(reply->keys_);
            completion(std::move(reply->page_));
        })};
    if (posted)
    {
        searchQuery_ = std::move(query);
        searchRequest_.emplace(std::move(context));
    }
    return posted;
}

app::Status LocalPlaybackSession::Impl::play_search_result(std::string_view key)
{
    if (auto ready{queue_ready()}; !ready)
        return ready;
    const auto found{searchResults_.find(key)};
    if (found == searchResults_.end() || !searchGeneration_.active())
        return failure(domain::ErrorCode::NotFound, "local_playback.saved_source_unavailable");
    const auto asset{found->second};
    auto       context{operation(domain::SteadyTimePoint::clock::now() + 5s)};
    context.provider_ = services_.local_provider_id();
    auto posted{root_.post(
        app::WorkerDomain::Plugin, context,
        [this, asset, source = searchGeneration_](const domain::OperationContext& request,
                                                  std::stop_token                 stop) -> app::Status {
            const std::stop_callback cancel{stop, [&request] { request.cancellation_.cancel(); }};
            auto selectedProvider{services_.local_provider_for(request, plugin::ProviderCapability::Playback, &source)};
            if (!selectedProvider)
                return std::unexpected{std::move(selectedProvider.error())};
            /* en: A result key identifies a source only. Check the grant and file identity before editing
             * the queue. Playback reissues its own reference and resolves on the original provider.
             * zh_CN: 结果键只定位来源。编辑队列前复验授权和文件身份。起播时重新签发引用并由原音源解析。 */
            const auto host{services_.make_track_host(LocalFileLifetime::UserSelection)};
            return host->reissue_asset_ref(asset, request).transform([](auto) {});
        },
        [this, asset, source = searchGeneration_, expected = queue_->revision_,
         generation = player_.snapshot().generation_,
         epoch      = sourceEpoch_](domain::OperationId, app::Status result) noexcept {
            queueEditPending_ = false;
            if (closing_ || epoch != sourceEpoch_)
                return;
            if (!result)
            {
                queueError_ = std::move(result.error());
                return;
            }
            if (!source.active())
            {
                queueError_ = failure(domain::ErrorCode::Cancelled, "search.cancelled").error();
                return;
            }
            try
            {
                auto request{operation(domain::SteadyTimePoint::clock::now() + 5s)};
                request.provider_ = services_.local_provider_id();
                const domain::QueueItemId item{domain::Uuid::random_v4()};
                auto                      inserted{write_queue(
                    request,
                    [this, asset, item, expected,
                     source](const domain::OperationContext& current) -> domain::Result<data::LocalQueueSnapshot> {
                        if (!source.active())
                            return std::unexpected{
                                failure(domain::ErrorCode::Cancelled, "search.cancelled", current.operationId_)
                                    .error()};
                        return services_.database().play_local_source(asset, item, expected, current);
                    },
                    [this, item, generation, epoch, source](const data::LocalQueueSnapshot& committed) {
                        if (source.active())
                            play_inserted(committed, item, generation, epoch);
                    })};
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
} /* namespace tone_ferry::platform::arch */
