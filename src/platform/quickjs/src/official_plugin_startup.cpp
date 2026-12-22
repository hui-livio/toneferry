module;

#include <cerrno>
#include <csignal>
#include <poll.h>
#include <sys/socket.h>

module ToneFerry.Platform.QuickJS;

import std;
import :StartupProcess;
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

constexpr auto        kLifecycleLimit    = 5s;
constexpr auto        kCancellationPoll  = 5ms;
constexpr std::size_t kChannelChunkBytes = 64U * 1024U;

struct WorkerWait
{
    const domain::OperationContext& operation_;
    domain::SteadyTimePoint         deadline_;
    std::string_view                deadlineKey_;

    [[nodiscard]] bool active() const noexcept
    {
        return !operation_.cancellation_.is_cancelled() && Clock::now() < deadline_;
    }

    [[nodiscard]] std::unexpected<domain::ServiceError> fail(domain::ErrorCode code, std::string_view key) const
    {
        return std::unexpected(domain::ServiceError{
            .code_        = code,
            .messageKey_  = std::string{key},
            .provider_    = operation_.provider_,
            .operation_   = operation_.operationId_,
            .safeDetails_ = {},
        });
    }

    [[nodiscard]] domain::Result<void> check() const
    {
        const auto now = Clock::now();
        if (auto status = operation_.check_active(now); !status)
        {
            return status;
        }
        if (now >= deadline_)
        {
            return fail(domain::ErrorCode::DeadlineExceeded, deadlineKey_);
        }
        return {};
    }

    [[nodiscard]] int poll_timeout() const noexcept
    {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline_ - Clock::now());
        return static_cast<int>(std::clamp(left, 0ms, kCancellationPoll).count());
    }
};

[[nodiscard]] detail::Launch wait_for_launch(detail::WorkerProcess& worker, const WorkerWait& wait) noexcept
{
    while (wait.active())
    {
        if (const auto launch = worker.wait_for_launch(std::chrono::milliseconds{wait.poll_timeout()});
            launch != detail::Launch::Pending)
        {
            return launch;
        }
    }
    return detail::Launch::Pending;
}

[[nodiscard]] bool wait_for_success(detail::WorkerProcess& worker, const WorkerWait& wait) noexcept
{
    while (wait.active())
    {
        if (const auto exit = worker.poll_exit(); exit != detail::Exit::Pending)
        {
            return exit == detail::Exit::Success;
        }
        static_cast<void>(::poll(nullptr, 0, wait.poll_timeout()));
    }
    return false;
}

[[nodiscard]] domain::Result<void> report_cleanup(domain::Result<void> result, detail::Cleanup cleanup)
{
    if (result)
    {
        return result;
    }
    using detail::Cleanup;
    switch (cleanup)
    {
    case Cleanup::PendingLaunch:
        result.error().safeDetails_.emplace("workerCleanup", "pending_launch");
        break;
    case Cleanup::PendingReap:
        result.error().safeDetails_.emplace("workerCleanup", "pending_reap");
        break;
    case Cleanup::SignalFailed:
        result.error().safeDetails_.emplace("workerCleanup", "signal_failed");
        break;
    case Cleanup::Done:
        break;
    }
    return result;
}

template <typename Byte, std::size_t Extent, typename Io>
[[nodiscard]] bool transfer(int channel, std::span<Byte, Extent> data, short event, const WorkerWait& wait,
                            Io io) noexcept
{
    std::span<Byte> remaining = data;
    while (!remaining.empty() && wait.active())
    {
        pollfd     descriptor{.fd = channel, .events = event, .revents = 0};
        const auto ready = ::poll(&descriptor, 1, wait.poll_timeout());
        if ((ready < 0 && errno == EINTR) || ready == 0)
        {
            continue;
        }
        if (ready < 0 || (descriptor.revents & POLLNVAL) != 0 || !wait.active())
        {
            return false;
        }
        const auto size = io(channel, remaining.data(), std::min(remaining.size(), kChannelChunkBytes));
        if (size < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
        {
            continue;
        }
        if (size <= 0)
        {
            return false;
        }
        remaining = remaining.subspan(static_cast<std::size_t>(size));
    }
    return remaining.empty();
}

constexpr auto kSend{[](int fd, const std::byte* data, std::size_t size) noexcept {
    return ::send(fd, data, size, MSG_DONTWAIT | MSG_NOSIGNAL);
}};

constexpr auto kReceive{
    [](int fd, std::byte* data, std::size_t size) noexcept { return ::recv(fd, data, size, MSG_DONTWAIT); }};

bool send_request(int channel, std::span<const std::byte> archive, const plugin::Ed25519PublicKey& key,
                  detail::StartupMode mode, const WorkerWait& wait)
{
    const detail::StartupRequest request{.version_     = detail::kStartupProtocolVersion,
                                         .archiveSize_ = static_cast<std::uint32_t>(archive.size()),
                                         .parentPid_   = static_cast<std::uint32_t>(::getpid()),
                                         .mode_        = mode,
                                         .key_         = key};
    return transfer(channel, std::as_bytes(std::span{&request, 1}), POLLOUT, wait, kSend) &&
           transfer(channel, archive, POLLOUT, wait, kSend);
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

    struct sigaction disposition{};
    if (::sigaction(SIGCHLD, nullptr, &disposition) != 0 || (disposition.sa_flags & SA_NOCLDWAIT) != 0 ||
        ((disposition.sa_flags & SA_SIGINFO) == 0 && disposition.sa_handler == SIG_IGN))
    {
        return wait.fail(domain::ErrorCode::InvalidState, "plugin.runtime_worker_reaping_unavailable");
    }
    std::array<int, 2> channels{};
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, channels.data()) != 0)
    {
        return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_channel_failed");
    }
    channel.emplace(channels[0]);
    detail::Fd childChannel{channels[1]};
    if (auto status = wait.check(); !status)
    {
        return status;
    }
    const auto dispatch = worker.start(trustedWorker.native(), std::move(childChannel));
    if (auto status = wait.check(); !status)
    {
        return report_cleanup(std::move(status), worker.stop());
    }
    if (dispatch == detail::Dispatch::Busy)
    {
        return wait.fail(domain::ErrorCode::Busy, "plugin.runtime_worker_reaper_unavailable");
    }
    if (dispatch == detail::Dispatch::Failed)
    {
        return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_start_failed");
    }
    const auto launch = wait_for_launch(worker, wait);
    if (auto status = wait.check(); !status)
    {
        return report_cleanup(std::move(status), worker.stop());
    }
    if (launch != detail::Launch::Started)
    {
        return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_start_failed");
    }

    detail::StartupReply reply{};
    const bool           completed{
        send_request(channel->get(), archive, *officialKey, mode, wait) &&
        transfer(channel->get(), std::as_writable_bytes(std::span{&reply, 1}), POLLIN, wait, kReceive) &&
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
        const bool readVersion{
            transfer(channel->get(), std::as_writable_bytes(std::span{logger->version_}), POLLIN, wait, kReceive)};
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
        /* 初始化失败时，Worker 写完错误后自行退出。 */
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
    detail::WorkerProcess               worker_;
    std::optional<detail::Fd>           channel_;
    std::optional<domain::Result<void>> shutdownResult_;
    ProviderLogger                      logger_;
    StorageHost                         storage_;
    StorageWriter                       writer_;
    std::optional<StorageScope>         scope_;
    bool                                calling_{};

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

std::string_view media_error_code(domain::ErrorCode code) noexcept
{
    using enum domain::ErrorCode;
    switch (code)
    {
    case InvalidArgument:
        return "invalid_argument";
    case InvalidState:
        return "invalid_state";
    case NotFound:
        return "not_found";
    case Conflict:
        return "conflict";
    case Cancelled:
        return "cancelled";
    case DeadlineExceeded:
        return "deadline_exceeded";
    case Busy:
        return "busy";
    case Unsupported:
        return "unsupported";
    case Unauthorized:
        return "unauthorized";
    case Forbidden:
        return "forbidden";
    case NetworkUnavailable:
        return "network_unavailable";
    case RateLimited:
        return "rate_limited";
    case ProviderUnavailable:
        return "provider_unavailable";
    case ResolveFailed:
        return "resolve_failed";
    case StreamOpenFailed:
        return "stream_open_failed";
    case DecodeFailed:
        return "decode_failed";
    case AudioDeviceUnavailable:
        return "audio_device_unavailable";
    case StorageFailure:
        return "storage_failure";
    case PluginFailure:
        return "plugin_failure";
    case IntegrityFailure:
        return "integrity_failure";
    case CredentialExpired:
        return "credential_expired";
    case ReauthRequired:
        return "reauth_required";
    case CredentialStoreUnavailable:
        return "credential_store_unavailable";
    case AuthMethodUnsupported:
        return "auth_method_unsupported";
    case AuthActionExpired:
        return "auth_action_expired";
    case AuthUserCancelled:
        return "auth_user_cancelled";
    case AuthInputInvalid:
        return "auth_input_invalid";
    case AuthRateLimited:
        return "auth_rate_limited";
    case AuthBrowserCallbackRejected:
        return "auth_browser_callback_rejected";
    case AuthCredentialRejected:
        return "auth_credential_rejected";
    case AuthProviderUnavailable:
        return "auth_provider_unavailable";
    case OutcomeUnknown:
        return "outcome_unknown";
    case Internal:
        return "internal";
    }
    return "internal";
}

detail::MediaReply media_error(const domain::ServiceError& error)
{
    detail::MediaReply reply{.retryable_ = error.retryable_, .userActionRequired_ = error.userActionRequired_};
    std::ranges::copy(media_error_code(error.code_), reply.code_.begin());
    const auto reason{error.safeDetails_.find("reason")};
    const bool quota{error.code_ == domain::ErrorCode::StorageFailure && reason != error.safeDetails_.end() &&
                     reason->second == "StorageQuotaExceeded"};
    const std::string_view key{quota ? std::string_view{"plugin.storage_quota_exceeded"} : error.messageKey_};
    const bool             stableKey{
        !key.empty() && key.size() < reply.messageKey_.size() && std::ranges::all_of(key, [](char value) {
            return (value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') || value == '_' || value == '.';
        })};
    std::ranges::copy(stableKey ? key : "local_media.host_failure", reply.messageKey_.begin());
    return reply;
}

/* en: A framing failure closes the session. Never allocate from an unbounded length or expose a batch prefix.
 * zh_CN: 帧错误会关闭会话；不按未校验长度分配内存，也不向宿主交付部分批次。 */
std::optional<std::vector<StorageWrite>> receive_storage_batch(int channel, const WorkerWait& wait)
{
    const auto    read{[&](auto bytes) { return transfer(channel, bytes, POLLIN, wait, kReceive); }};
    const auto    word{[&](std::uint32_t& n) { return read(std::as_writable_bytes(std::span{&n, 1})); }};
    std::uint32_t count{};
    if (!word(count) || count > detail::kStorageBatchMax)
        return std::nullopt;
    std::vector<StorageWrite> batch;
    batch.reserve(count);
    auto remaining{detail::kStorageBatchBytes};
    for (std::uint32_t i{}; i < count; ++i)
    {
        std::uint32_t keyLen{}, byteLen{};
        if (!word(keyLen) || !word(byteLen) || keyLen > detail::kStorageKeyMax || keyLen > remaining)
            return std::nullopt;
        remaining -= keyLen;
        const bool set{byteLen != detail::kStorageMissing};
        if (set && (byteLen > detail::kStorageValueMax || byteLen > remaining))
            return std::nullopt;
        auto& change{batch.emplace_back()};
        change.key_.resize(keyLen);
        if (!read(std::as_writable_bytes(std::span{change.key_})))
            return std::nullopt;
        if (set)
        {
            remaining -= byteLen;
            if (!read(std::span{change.value_.emplace(byteLen)}))
                return std::nullopt;
        }
    }
    return batch;
}

domain::Result<void> validate_storage_batch(const std::vector<StorageWrite>& batch, const StorageScope& scope,
                                            const WorkerWait& wait)
{
    /* en: Only final sets contribute to the minimum possible occupancy. The writer must check existing rows atomically.
     * zh_CN: 仅最终保留的键计入最低占用量；写入回调必须在事务内核对已有记录。 */
    std::map<std::string_view, std::size_t> sizes;
    for (const auto& [key, value] : batch)
    {
        if (auto active{wait.check()}; !active)
            return active;
        if (!value)
            sizes.erase(key);
        else
        {
            if (value->empty() ||
                !plugin::storage_json_allowed({reinterpret_cast<const char*>(value->data()), value->size()}))
                return wait.fail(domain::ErrorCode::Forbidden, "plugin.storage_payload_forbidden");
            sizes[key] = value->size();
        }
    }
    std::size_t bytes{};
    for (const auto size : sizes | std::views::values)
        bytes += size;
    if (sizes.size() > scope.maxKeys_ || bytes > scope.quotaBytes_)
        return wait.fail(domain::ErrorCode::StorageFailure, "plugin.storage_quota_exceeded");
    return {};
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
    const int channel{channel_->get()};
    if (channel < 0)
    {
        return wait.fail(domain::ErrorCode::InvalidState, "plugin.runtime_provider_session_closed");
    }
    const auto ticket{make_media_ticket()};
    const auto send{[&]<typename T>(const T& message) {
        return transfer(channel, std::as_bytes(std::span{&message, 1}), POLLOUT, wait, kSend);
    }};
    const auto receive{[&]<typename T>(T& message) {
        return transfer(channel, std::as_writable_bytes(std::span{&message, 1}), POLLIN, wait, kReceive);
    }};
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
    const bool readOnly{command == detail::SessionCommand::GetLyrics || command == detail::SessionCommand::Search};
    const std::uint8_t grant{readOnly ? std::uint8_t{0}
                                      : static_cast<std::uint8_t>((scope_ ? detail::kStorageRead : 0) |
                                                                  (writer_ ? detail::kStorageWrite : 0))};
    bool               commitUnconfirmed{};
    if (send(command) && send(ticket) && send(grant))
    {
        while (receive(event) && wait.active())
        {
            if (event == detail::ProviderEvent::Complete)
            {
                complete = receive(reply);
                break;
            }
            if (event == detail::ProviderEvent::HostCall && !dispatched)
            {
                dispatched = true;
                if (!send(hostCall()))
                    break;
                continue;
            }
            /* en: Lyrics and search are read-only even when the signed provider also has storage grants.
               zh_CN: 即使已签名音源另有存储授权，歌词与搜索请求仍是只读。 */
            if (readOnly)
                break;
            if (event == detail::ProviderEvent::StorageApply)
            {
                auto batch{receive_storage_batch(channel, wait)};
                if (!batch || !wait.active())
                    break;
                domain::Result<void> result{scope_ && writer_
                                                ? validate_storage_batch(*batch, *scope_, wait)
                                                : domain::Result<void>{wait.fail(domain::ErrorCode::Forbidden,
                                                                                 "plugin.storage_permission_missing")}};
                if (result)
                {
                    auto operation{wait.operation_};
                    operation.deadline_ = wait.deadline_;
                    if (!wait.active())
                        break;
                    try
                    {
                        result = writer_(*scope_, std::move(*batch), operation);
                    }
                    catch (...)
                    {
                        result = wait.fail(domain::ErrorCode::OutcomeUnknown, "plugin.storage_commit_unconfirmed");
                    }
                }
                const bool outcomeUnknown{!result && result.error().code_ == domain::ErrorCode::OutcomeUnknown};
                if (outcomeUnknown)
                    result.error().retryable_ = false;
                /* en: A socket send does not acknowledge the write. Keep possible commits until the call completes.
                 * zh_CN: 写入套接字不代表写回执已确认；可能已提交的写入须跟踪到调用完成。 */
                commitUnconfirmed |= result.has_value() || outcomeUnknown;
                if (!send(result ? detail::MediaReply{.ok_ = 1} : media_error(result.error())))
                    break;
                continue;
            }
            if (event != detail::ProviderEvent::StorageGet || !scope_)
                break;
            std::uint32_t size{};
            if (!receive(size) || size > detail::kStorageKeyMax)
                break;
            std::string key(size, '\0');
            if (!transfer(channel, std::as_writable_bytes(std::span{key}), POLLIN, wait, kReceive) || !wait.active())
                break;
            auto operation{wait.operation_};
            operation.deadline_ = wait.deadline_;
            auto value{storage_(*scope_, key, operation)};
            if (value && *value &&
                ((*value)->size() > detail::kStorageValueMax || (*value)->size() > scope_->quotaBytes_))
                value = wait.fail(domain::ErrorCode::StorageFailure, "plugin.storage_value_size");
            if (!value)
            {
                if (!send(detail::kStorageError) || !send(media_error(value.error())))
                    break;
            }
            else if (!*value)
            {
                if (!send(detail::kStorageMissing))
                    break;
            }
            else if (!send(static_cast<std::uint32_t>((*value)->size())) ||
                     !transfer(channel, std::span<const std::byte>{**value}, POLLOUT, wait, kSend))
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
    if (commitUnconfirmed && !complete)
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
    if (storage)
    {
        /* en: Derive authority from the pinned archive, never from the worker or its reported version.
           zh_CN: 只从固定公钥验证过的包提取授权，不使用 Worker 提供的版本或身份。 */
        if (auto active{wait.check()}; !active)
            return std::unexpected{std::move(active.error())};
        auto verified{plugin::verify_official_local_plugin(archive, officialKey)};
        if (!verified)
            return std::unexpected{std::move(verified.error())};
        auto plan{plugin::prepare_official_local_plugin(std::move(*verified), plugin::kOfficialLocalQuickJsVersion)};
        if (!plan)
            return std::unexpected{std::move(plan.error())};
        if (auto permission{plan->host_grants().storage_};
            permission && permission->maxKeys_ && permission->quotaBytes_)
        {
            auto manifest{plan->manifest()};
            state.scope_.emplace(StorageScope{domain::PluginId{std::move(manifest.id_)}, std::move(manifest.version_),
                                              permission->quotaBytes_, permission->maxKeys_});
            state.storage_ = std::move(storage);
            state.writer_  = std::move(writer);
        }
    }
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
    const int            channel{state.channel_->get()};
    const bool completed{transfer(channel, std::as_bytes(std::span{&command, 1}), POLLOUT, wait, kSend) &&
                         transfer(channel, std::as_writable_bytes(std::span{&reply, 1}), POLLIN, wait, kReceive) &&
                         wait_for_success(state.worker_, wait)};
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
