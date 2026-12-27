module ToneFerry.Platform.QuickJS;

import std;
import :WorkerSession;
import :WorkerChannel;
import :HostReply;
import :SessionStorage;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.QuickJS.Protocol;

namespace tone_ferry::platform::quickjs
{
namespace
{

namespace domain = core::domain;
namespace plugin = core::plugin;
using Clock      = std::chrono::steady_clock;
using namespace std::chrono_literals;

using detail::kLifecycleLimit;
using detail::media_error;
using detail::WorkerChannel;
using detail::WorkerWait;

struct ProviderLogger
{
    ProviderLogSink   sink_{};
    std::string       version_{};
    Clock::time_point windowStart_{};
    unsigned          count_{};

    void emit(detail::LogEvent event, const WorkerWait& wait) noexcept
    {
        if (event == detail::LogEvent::None || !sink_ || !wait.active())
        {
            return;
        }
        constexpr auto     kWindow{1min};
        constexpr unsigned kLimit{100};
        const auto         now{Clock::now()};
        if (count_ == 0 || now - windowStart_ >= kWindow)
        {
            windowStart_ = now;
            count_       = 0;
        }
        if (count_ == kLimit)
        {
            return;
        }
        ++count_;
        constexpr std::string_view kId{plugin::kOfficialLocalPluginId};
        sink_({.event_      = detail::log_name(event),
               .pluginId_   = kId,
               .providerId_ = kId,
               .version_    = version_,
               .operation_  = wait.operation_.operationId_});
    }
};

detail::MediaTicket make_media_ticket()
{
    detail::MediaTicket ticket{};
    std::ranges::copy(domain::Uuid::random_v4().to_string(), ticket.begin());
    return ticket;
}

domain::Result<void> check_media_call(const domain::OperationContext& context, const domain::ProviderId& id)
{
    if (auto status{plugin::validate_local_media_context(context, Clock::now())}; !status)
    {
        return status;
    }
    if (*context.provider_ != id)
    {
        return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::Forbidden,
                                                    .messageKey_  = "plugin.runtime_provider_scope_mismatch",
                                                    .provider_    = context.provider_,
                                                    .operation_   = context.operationId_,
                                                    .safeDetails_ = {}});
    }
    return {};
}

} /* namespace */

struct LocalProviderSession::State
{
    explicit State(plugin::ProviderManifest manifest)
        : id_{std::move(manifest.id_)}, capabilities_{std::move(manifest.capabilities_)}
    {
    }

    domain::ProviderId                      id_;
    std::vector<plugin::ProviderCapability> capabilities_;
    detail::WorkerSession                   worker_;
    ProviderLogger                          logger_;
    std::optional<detail::SessionStorage>   storage_;

    [[nodiscard]] domain::Result<void>
    read_page(detail::SessionCommand command, const domain::OperationContext& operation,
              const std::function<domain::Result<void>(const domain::OperationContext&)>& loader);

    template <typename HostCall>
    [[nodiscard]] domain::Result<void> call(detail::SessionCommand command, const WorkerWait& wait, HostCall hostCall);
};

template <typename HostCall>
domain::Result<void> LocalProviderSession::State::call(detail::SessionCommand command, const WorkerWait& wait,
                                                       HostCall hostCall)
{
    if (auto status{wait.check()}; !status)
    {
        return status;
    }
    if (auto status{check_media_call(wait.operation_, id_)}; !status)
    {
        return status;
    }
    return worker_.run(wait, [&](const WorkerChannel& io) -> detail::ExchangeResult {
        const auto            ticket{make_media_ticket()};
        detail::ProviderEvent event{detail::ProviderEvent::HostCall};
        bool                  complete{};
        bool                  dispatched{};
        detail::StartupReply  reply{};
        detail::StorageCall   storage{storage_, command, io, wait};
        if (io.send(command) && io.send(ticket) && io.send(storage.grant()))
        {
            while (io.receive(event) && wait.active())
            {
                if (event == detail::ProviderEvent::Complete)
                {
                    complete = io.receive(reply);
                    break;
                }
                if (event == detail::ProviderEvent::HostCall && !dispatched)
                {
                    dispatched = true;
                    if (!io.send(hostCall()))
                        break;
                    continue;
                }
                if (!storage.dispatch(event))
                    break;
            }
        }
        auto status{wait.check()};
        if (status)
        {
            status = complete ? decode_reply(reply, wait)
                              : wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_failed");
        }
        const auto expectedLog{command == detail::SessionCommand::ImportLocal       ? detail::LogEvent::Imported
                               : command == detail::SessionCommand::ResolvePlayback ? detail::LogEvent::PlaybackResolved
                                                                                    : detail::LogEvent::None};
        if (status && (reply.providerVersionSize_ != 0 || !detail::log_matches(reply.log_, expectedLog)))
        {
            status = wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_reply_invalid");
        }
        if (status && !dispatched)
        {
            status = wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_provider_result_invalid");
        }
        /* en: An unsupported method leaves a complete reply and the next command can reuse the worker.
           zh_CN: 不支持的方法返回完整回执，下一条命令仍可复用该 Worker。 */
        if (status || (complete && status.error().code_ == domain::ErrorCode::Unsupported))
        {
            if (status)
            {
                logger_.emit(reply.log_, wait);
            }
            return {std::move(status), true};
        }
        /* en: A lost reply or expired call cannot turn an uncertain commit into a retryable transport error.
         * zh_CN: 回包丢失或调用超时不能将未知提交结果变成可重试的传输错误。 */
        if (storage.commit_unconfirmed() && !complete)
            status = wait.fail(domain::ErrorCode::OutcomeUnknown, "plugin.storage_commit_unconfirmed");
        return {std::move(status), false};
    });
}

domain::Result<plugin::LocalMediaDescription>
LocalProviderSession::import_local(plugin::LocalMediaHost& host, const plugin::AssetRef& asset,
                                   const domain::OperationContext& operation)
{
    auto context{operation};
    context.deadline_ = std::min(context.deadline_, Clock::now() + kLifecycleLimit);
    const WorkerWait wait{
        .operation_ = operation, .deadline_ = context.deadline_, .deadlineKey_ = "plugin.runtime_provider_deadline"};
    std::optional<domain::Result<plugin::LocalMediaDescription>> reply{};
    auto status{state_->call(detail::SessionCommand::ImportLocal, wait, [&] {
        reply.emplace(host.describe(asset, context));
        if (*reply && (*reply)->displayName_.size() > detail::MediaReply{}.title_.size())
        {
            reply.emplace(wait.fail(domain::ErrorCode::InvalidArgument, "local_media.display_name_too_long"));
        }
        if (!*reply)
        {
            return media_error(reply->error());
        }
        detail::MediaReply result{.titleSize_ = static_cast<std::uint32_t>((*reply)->displayName_.size()), .ok_ = 1};
        std::ranges::copy((*reply)->asset_.value().to_string(), result.value_.begin());
        std::ranges::copy((*reply)->displayName_, result.title_.begin());
        return result;
    })};
    if (!status)
    {
        return std::unexpected(std::move(status.error()));
    }
    return std::move(*reply);
}

domain::Result<plugin::PlaybackRef> LocalProviderSession::resolve_playback(plugin::LocalMediaHost&         host,
                                                                           const plugin::AssetRef&         asset,
                                                                           const domain::OperationContext& operation)
{
    const WorkerWait wait{.operation_   = operation,
                          .deadline_    = std::min(operation.deadline_, Clock::now() + kLifecycleLimit),
                          .deadlineKey_ = "plugin.runtime_provider_deadline"};
    std::optional<domain::Result<plugin::PlaybackRef>> reply{};
    const auto                                         discard{[&] {
        if (reply && *reply)
        {
            host.discard_unpublished_playback_ref(**reply);
        }
    }};
    auto                                               status{[&] {
        try
        {
            return state_->call(detail::SessionCommand::ResolvePlayback, wait, [&] {
                const auto alias{make_media_ticket()};
                reply.emplace(host.create_playback_ref(asset, operation));
                return *reply ? detail::MediaReply{.ok_ = 1, .value_ = alias} : media_error(reply->error());
            });
        }
        catch (...)
        {
            discard();
            throw;
        }
    }()};
    if (!status)
    {
        discard();
        return std::unexpected(std::move(status.error()));
    }
    return std::move(*reply);
}

domain::Result<void>
LocalProviderSession::get_lyrics(const domain::OperationContext&                                             operation,
                                 const std::function<domain::Result<void>(const domain::OperationContext&)>& loader)
{
    return state_->read_page(detail::SessionCommand::GetLyrics, operation, loader);
}

domain::Result<void>
LocalProviderSession::search(const domain::OperationContext&                                             operation,
                             const std::function<domain::Result<void>(const domain::OperationContext&)>& loader)
{
    return state_->read_page(detail::SessionCommand::Search, operation, loader);
}

domain::Result<void> LocalProviderSession::State::read_page(
    detail::SessionCommand command, const domain::OperationContext& operation,
    const std::function<domain::Result<void>(const domain::OperationContext&)>& loader)
{
    auto context{operation};
    context.deadline_ = std::min(context.deadline_, Clock::now() + kLifecycleLimit);
    const WorkerWait wait{
        .operation_ = operation, .deadline_ = context.deadline_, .deadlineKey_ = "plugin.runtime_provider_deadline"};
    if (command == detail::SessionCommand::Search && operation.account_)
        return wait.fail(domain::ErrorCode::Forbidden, "local_media.search_scope");
    if (!loader)
        return wait.fail(domain::ErrorCode::InvalidArgument, command == detail::SessionCommand::Search
                                                                 ? "local_media.query_missing"
                                                                 : "lyrics.reader_missing");
    std::optional<domain::Result<void>> reply;
    auto                                status{call(command, wait, [&] {
        reply.emplace(loader(context));
        /* en: Treat the Worker as a dispatcher, keeping lyrics and query pages on the host. Only a fresh receipt crosses IPC.
           zh_CN: Worker 仅负责分派，不持有本地歌词和查询页；跨进程只传新的回执。 */
        return *reply ? detail::MediaReply{.ok_ = 1, .value_ = make_media_ticket()} : media_error(reply->error());
    })};
    return status ? std::move(*reply) : std::move(status);
}

bool LocalProviderSession::channel_open() const noexcept
{
    return state_->worker_.channel_open();
}

const domain::ProviderId& LocalProviderSession::provider_id() const noexcept
{
    return state_->id_;
}

std::span<const plugin::ProviderCapability> LocalProviderSession::capabilities() const noexcept
{
    return state_->capabilities_;
}

LocalProviderSession::LocalProviderSession(plugin::ProviderManifest manifest)
    : state_{std::make_unique<State>(std::move(manifest))}
{
}

LocalProviderSession::~LocalProviderSession() = default;

domain::Result<std::unique_ptr<LocalProviderSession>>
LocalProviderSession::start(const std::filesystem::path& trustedWorker, std::span<const std::byte> archive,
                            const std::optional<plugin::Ed25519PublicKey>& officialKey,
                            const domain::OperationContext& operation, ProviderLogSink logger, StorageHost storage,
                            StorageWriter writer)
{
    const WorkerWait wait{.operation_   = operation,
                          .deadline_    = std::min(operation.deadline_, Clock::now() + kLifecycleLimit),
                          .deadlineKey_ = "plugin.runtime_startup_deadline"};
    /* en: Derive routing and storage from the same pinned package. Only expose the session after
       the worker independently verifies the package and checks the declared methods.
       zh_CN: 路由与存储授权取自同一固定公钥验签包。Worker 独立验签并检查声明的方法后才交付会话。 */
    if (auto active{wait.check()}; !active)
        return std::unexpected{std::move(active.error())};
    auto verified{plugin::verify_official_local_plugin(archive, officialKey)};
    if (!verified)
        return std::unexpected{std::move(verified.error())};
    auto plan{plugin::prepare_official_local_plugin(std::move(*verified), plugin::kOfficialLocalQuickJsVersion)};
    if (!plan)
        return std::unexpected{std::move(plan.error())};
    std::unique_ptr<LocalProviderSession> session{new LocalProviderSession{plan->manifest()}};
    auto&                                 state{*session->state_};
    state.logger_.sink_ = std::move(logger);
    state.storage_      = detail::bind_storage(*plan, std::move(storage), std::move(writer));
    auto info{state.worker_.start(trustedWorker, archive, officialKey, wait)};
    if (!info)
        return std::unexpected{std::move(info.error())};
    state.logger_.version_ = std::move(info->version_);
    state.logger_.emit(info->log_, wait);
    return session;
}

domain::Result<void> LocalProviderSession::shutdown(const domain::OperationContext& operation)
{
    const WorkerWait wait{.operation_   = operation,
                          .deadline_    = std::min(operation.deadline_, Clock::now() + kLifecycleLimit),
                          .deadlineKey_ = "plugin.runtime_shutdown_deadline"};
    auto             event{state_->worker_.shutdown(wait)};
    if (!event)
        return std::unexpected{std::move(event.error())};
    state_->logger_.emit(*event, wait);
    return {};
}

} /* namespace tone_ferry::platform::quickjs */
