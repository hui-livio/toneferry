module;

#include <unistd.h>

module ToneFerry.Platform.QuickJS;

import std;
import :StartupProcess;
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

constexpr auto kLifecycleLimit = 5s;
using detail::media_error;
using detail::WorkerChannel;
using detail::WorkerWait;

bool send_request(const WorkerChannel& channel, std::span<const std::byte> archive, const plugin::Ed25519PublicKey& key,
                  detail::StartupMode mode)
{
    const detail::StartupRequest request{.version_     = detail::kStartupProtocolVersion,
                                         .archiveSize_ = static_cast<std::uint32_t>(archive.size()),
                                         .parentPid_   = static_cast<std::uint32_t>(::getpid()),
                                         .mode_        = mode,
                                         .key_         = key};
    return channel.send(request) && channel.send_bytes(archive);
}

std::optional<domain::ErrorCode> decode_status(detail::StartupStatus status) noexcept
{
    switch (status)
    {
    case detail::StartupStatus::IntegrityFailure:
        return domain::ErrorCode::IntegrityFailure;
    case detail::StartupStatus::Unsupported:
        return domain::ErrorCode::Unsupported;
    case detail::StartupStatus::Forbidden:
        return domain::ErrorCode::Forbidden;
    case detail::StartupStatus::PluginFailure:
        return domain::ErrorCode::PluginFailure;
    case detail::StartupStatus::InvalidState:
        return domain::ErrorCode::InvalidState;
    default:
        return std::nullopt;
    }
}

domain::Result<void> decode_reply(const detail::StartupReply& reply, const WorkerWait& wait)
{
    const auto             end = std::ranges::find(reply.messageKey_, '\0');
    const std::string_view key{reply.messageKey_.data(), static_cast<std::size_t>(end - reply.messageKey_.begin())};
    if (reply.version_ == detail::kStartupProtocolVersion && end != reply.messageKey_.end())
    {
        if (reply.status_ == detail::StartupStatus::Ok && key.empty())
        {
            return {};
        }
        const auto isKeyChar = [](char c) { return (c >= 'a' && c <= 'z') || c == '_' || c == '.'; };
        if (const auto code = decode_status(reply.status_);
            code && key.starts_with("plugin.") && std::ranges::all_of(key, isKeyChar))
        {
            return wait.fail(*code, key);
        }
    }
    return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_reply_invalid");
}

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

bool log_matches(detail::LogEvent actual, detail::LogEvent expected) noexcept
{
    return actual == detail::LogEvent::None || actual == expected;
}

domain::Result<void> start_worker(const std::filesystem::path& trustedWorker, std::span<const std::byte> archive,
                                  const std::optional<plugin::Ed25519PublicKey>& officialKey, detail::StartupMode mode,
                                  const WorkerWait& wait, detail::WorkerProcess& worker,
                                  std::optional<detail::Fd>& channel, ProviderLogger* logger = nullptr)
{
    if (auto status = wait.check(); !status)
    {
        return status;
    }
    if (!officialKey)
    {
        return wait.fail(domain::ErrorCode::IntegrityFailure, "plugin.official_key_unconfigured");
    }
    if (archive.empty() || archive.size() > plugin::kOfficialPluginArchiveMaxBytes)
    {
        return wait.fail(domain::ErrorCode::IntegrityFailure, "plugin.package_size_invalid");
    }
    if (!trustedWorker.is_absolute() || trustedWorker.native().contains('\0'))
    {
        return wait.fail(domain::ErrorCode::InvalidArgument, "plugin.runtime_worker_path_invalid");
    }

    if (auto status{detail::launch_worker(trustedWorker, wait, worker, channel)}; !status)
        return status;

    const WorkerChannel  io{*channel, wait};
    detail::StartupReply reply{};
    const bool           completed{send_request(io, archive, *officialKey, mode) && io.receive(reply) &&
                                   (mode == detail::StartupMode::Session || wait_for_success(worker, wait))};
    if (auto status = wait.check(); !status)
    {
        return report_cleanup(std::move(status), worker.stop());
    }
    if (!completed)
    {
        return report_cleanup(wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_failed"),
                              worker.stop());
    }
    auto status{decode_reply(reply, wait)};
    if (status && logger)
    {
        if (reply.providerVersionSize_ == 0 || reply.providerVersionSize_ > detail::kProviderVersionMaxBytes ||
            !log_matches(reply.log_, detail::LogEvent::Initialized))
        {
            return report_cleanup(wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_reply_invalid"),
                                  worker.stop());
        }
        logger->version_.resize(reply.providerVersionSize_);
        const bool readVersion{io.receive_bytes(std::as_writable_bytes(std::span{logger->version_}))};
        if (auto active{wait.check()}; !active)
        {
            return report_cleanup(std::move(active), worker.stop());
        }
        const bool validVersion{std::ranges::all_of(logger->version_, [](char value) {
            return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9') ||
                   value == '.' || value == '-' || value == '+';
        })};
        if (!readVersion || !validVersion)
        {
            return report_cleanup(wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_reply_invalid"),
                                  worker.stop());
        }
        logger->emit(reply.log_, wait);
    }
    if (!status && mode == detail::StartupMode::Session)
    {
        /* en: On initialization failure the worker exits after sending the error.
           zh_CN: 初始化失败时，Worker 写完错误后自行退出。 */
        if (!wait_for_success(worker, wait))
        {
            return report_cleanup(std::move(status), worker.stop());
        }
    }
    return status;
}

} /* namespace */

domain::Result<void> check_official_plugin_startup(const std::filesystem::path&                   trustedWorker,
                                                   std::span<const std::byte>                     archive,
                                                   const std::optional<plugin::Ed25519PublicKey>& officialKey,
                                                   const domain::OperationContext&                operation)
{
    const WorkerWait          wait{.operation_   = operation,
                                   .deadline_    = std::min(operation.deadline_, Clock::now() + kLifecycleLimit),
                                   .deadlineKey_ = "plugin.runtime_startup_deadline"};
    detail::WorkerProcess     worker;
    std::optional<detail::Fd> channel;
    return start_worker(trustedWorker, archive, officialKey, detail::StartupMode::Check, wait, worker, channel);
}

struct LocalProviderSession::State
{
    detail::WorkerProcess                 worker_;
    std::optional<detail::Fd>             channel_;
    std::optional<domain::Result<void>>   shutdownResult_;
    ProviderLogger                        logger_;
    std::optional<detail::SessionStorage> storage_;
    bool                                  calling_{};

    [[nodiscard]] detail::Cleanup close() noexcept
    {
        channel_->close();
        return worker_.stop();
    }

    [[nodiscard]] domain::Result<void>
    read_page(detail::SessionCommand command, const domain::OperationContext& operation,
              const std::function<domain::Result<void>(const domain::OperationContext&)>& loader);

    template <typename HostCall>
    [[nodiscard]] domain::Result<void> call(detail::SessionCommand command, const WorkerWait& wait, HostCall hostCall);
};

namespace
{

detail::MediaTicket make_media_ticket()
{
    detail::MediaTicket ticket{};
    std::ranges::copy(domain::Uuid::random_v4().to_string(), ticket.begin());
    return ticket;
}

domain::Result<void> check_media_call(const domain::OperationContext& context)
{
    if (auto status{plugin::validate_local_media_context(context, Clock::now())}; !status)
    {
        return status;
    }
    if (context.provider_->value() != plugin::kOfficialLocalPluginId)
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

template <typename HostCall>
domain::Result<void> LocalProviderSession::State::call(detail::SessionCommand command, const WorkerWait& wait,
                                                       HostCall hostCall)
{
    if (auto status{wait.check()}; !status)
    {
        return status;
    }
    if (auto status{check_media_call(wait.operation_)}; !status)
    {
        return status;
    }
    if (calling_)
    {
        return wait.fail(domain::ErrorCode::Busy, "plugin.runtime_provider_call_in_progress");
    }
    if (channel_->get() < 0)
    {
        return wait.fail(domain::ErrorCode::InvalidState, "plugin.runtime_provider_session_closed");
    }
    const auto          ticket{make_media_ticket()};
    const WorkerChannel io{*channel_, wait};
    calling_ = true;

    struct EndCall
    {
        State& state_;
        bool   keep_{};

        ~EndCall()
        {
            if (!keep_)
            {
                static_cast<void>(state_.close());
            }
            state_.calling_ = false;
        }
    } end{*this};

    detail::ProviderEvent event{};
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
    if (status && (reply.providerVersionSize_ != 0 || !log_matches(reply.log_, expectedLog)))
    {
        status = wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_reply_invalid");
    }
    if (status && !dispatched)
    {
        status = wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_provider_result_invalid");
    }
    if (status || (complete && status.error().code_ == domain::ErrorCode::Unsupported))
    {
        if (status)
        {
            logger_.emit(reply.log_, wait);
        }
        end.keep_ = true;
        return status;
    }
    /* en: A lost reply or expired call cannot turn an uncertain commit into a retryable transport error.
     * zh_CN: 回包丢失或调用超时不能将未知提交结果变成可重试的传输错误。 */
    if (storage.commit_unconfirmed() && !complete)
        status = wait.fail(domain::ErrorCode::OutcomeUnknown, "plugin.storage_commit_unconfirmed");
    const auto cleanup{close()};
    end.keep_ = true;
    return report_cleanup(std::move(status), cleanup);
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
    return state_->channel_ && state_->channel_->get() >= 0;
}

LocalProviderSession::LocalProviderSession() : state_{std::make_unique<State>()}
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
    std::unique_ptr<LocalProviderSession> session{new LocalProviderSession};
    auto&                                 state{*session->state_};
    state.logger_.sink_ = std::move(logger);
    auto binding{detail::bind_storage(archive, officialKey, wait, std::move(storage), std::move(writer))};
    if (!binding)
        return std::unexpected{std::move(binding.error())};
    state.storage_ = std::move(*binding);
    if (auto status{start_worker(trustedWorker, archive, officialKey, detail::StartupMode::Session, wait, state.worker_,
                                 state.channel_, &state.logger_)};
        !status)
    {
        return std::unexpected(std::move(status.error()));
    }
    return session;
}

domain::Result<void> LocalProviderSession::shutdown(const domain::OperationContext& operation)
{
    auto& state{*state_};
    if (state.shutdownResult_)
    {
        return *state.shutdownResult_;
    }

    const WorkerWait wait{.operation_   = operation,
                          .deadline_    = std::min(operation.deadline_, Clock::now() + kLifecycleLimit),
                          .deadlineKey_ = "plugin.runtime_shutdown_deadline"};
    if (state.calling_)
    {
        return wait.fail(domain::ErrorCode::Busy, "plugin.runtime_provider_call_in_progress");
    }
    if (state.channel_->get() < 0)
    {
        state.shutdownResult_.emplace();
        return {};
    }
    const auto           command{detail::SessionCommand::Shutdown};
    detail::StartupReply reply{};
    const WorkerChannel  io{*state.channel_, wait};
    const bool           completed{io.send(command) && io.receive(reply) && wait_for_success(state.worker_, wait)};
    state.channel_->close();
    const auto cleanup{state.worker_.stop()};
    auto       status{wait.check()};
    if (status)
    {
        status = completed ? decode_reply(reply, wait)
                           : wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_failed");
    }
    if (status && (reply.providerVersionSize_ != 0 || !log_matches(reply.log_, detail::LogEvent::Disposed)))
    {
        status = wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_reply_invalid");
    }
    state.shutdownResult_.emplace(report_cleanup(std::move(status), cleanup));
    if (*state.shutdownResult_)
    {
        state.logger_.emit(reply.log_, wait);
    }
    return *state.shutdownResult_;
}

} /* namespace tone_ferry::platform::quickjs */
