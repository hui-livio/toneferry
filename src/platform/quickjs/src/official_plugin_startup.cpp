module;

#include <unistd.h>

module ToneFerry.Platform.QuickJS;

import std;
import :StartupProcess;
import :WorkerChannel;
import :WorkerSession;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.QuickJS.Protocol;

namespace tone_ferry::platform::quickjs
{
namespace detail
{

bool send_request(const WorkerChannel& channel, std::span<const std::byte> archive, const plugin::Ed25519PublicKey& key,
                  StartupMode mode)
{
    const StartupRequest request{.version_     = kStartupProtocolVersion,
                                 .archiveSize_ = static_cast<std::uint32_t>(archive.size()),
                                 .parentPid_   = static_cast<std::uint32_t>(::getpid()),
                                 .mode_        = mode,
                                 .key_         = key};
    return channel.send(request) && channel.send_bytes(archive);
}

std::optional<domain::ErrorCode> decode_status(StartupStatus status) noexcept
{
    switch (status)
    {
    case StartupStatus::IntegrityFailure:
        return domain::ErrorCode::IntegrityFailure;
    case StartupStatus::Unsupported:
        return domain::ErrorCode::Unsupported;
    case StartupStatus::Forbidden:
        return domain::ErrorCode::Forbidden;
    case StartupStatus::PluginFailure:
        return domain::ErrorCode::PluginFailure;
    case StartupStatus::InvalidState:
        return domain::ErrorCode::InvalidState;
    default:
        return std::nullopt;
    }
}

domain::Result<void> decode_reply(const StartupReply& reply, const WorkerWait& wait)
{
    const auto             end = std::ranges::find(reply.messageKey_, '\0');
    const std::string_view key{reply.messageKey_.data(), static_cast<std::size_t>(end - reply.messageKey_.begin())};
    if (reply.version_ == kStartupProtocolVersion && end != reply.messageKey_.end())
    {
        if (reply.status_ == StartupStatus::Ok && key.empty())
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

domain::Result<void> start_worker(const std::filesystem::path& trustedWorker, std::span<const std::byte> archive,
                                  const std::optional<plugin::Ed25519PublicKey>& officialKey, const WorkerWait& wait,
                                  WorkerProcess& worker, std::optional<Fd>& channel, WorkerInfo* info = nullptr)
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

    if (auto status{launch_worker(trustedWorker, wait, worker, channel)}; !status)
        return status;

    /* en: Only a persistent session consumes version metadata. A one-shot check waits for process exit.
       zh_CN: 只有持久会话读取版本信息，单次检查等待进程退出。 */
    const auto          mode{info ? StartupMode::Session : StartupMode::Check};
    const WorkerChannel io{*channel, wait};
    StartupReply        reply{};
    const bool          completed{send_request(io, archive, *officialKey, mode) && io.receive(reply) &&
                                  (mode == StartupMode::Session || wait_for_success(worker, wait))};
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
    if (status && info)
    {
        if (reply.providerVersionSize_ == 0 || reply.providerVersionSize_ > kProviderVersionMaxBytes ||
            !log_matches(reply.log_, LogEvent::Initialized))
        {
            return report_cleanup(wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_reply_invalid"),
                                  worker.stop());
        }
        info->version_.resize(reply.providerVersionSize_);
        const bool readVersion{io.receive_bytes(std::as_writable_bytes(std::span{info->version_}))};
        if (auto active{wait.check()}; !active)
        {
            return report_cleanup(std::move(active), worker.stop());
        }
        const bool validVersion{std::ranges::all_of(info->version_, [](char value) {
            return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9') ||
                   value == '.' || value == '-' || value == '+';
        })};
        if (!readVersion || !validVersion)
        {
            return report_cleanup(wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_reply_invalid"),
                                  worker.stop());
        }
        info->log_ = reply.log_;
    }
    if (!status && mode == StartupMode::Session)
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

domain::Result<WorkerInfo> WorkerSession::start(const std::filesystem::path&                   trustedWorker,
                                                std::span<const std::byte>                     archive,
                                                const std::optional<plugin::Ed25519PublicKey>& officialKey,
                                                const WorkerWait&                              wait)
{
    WorkerInfo info;
    if (auto status{start_worker(trustedWorker, archive, officialKey, wait, worker_, channel_, &info)}; !status)
        return std::unexpected{std::move(status.error())};
    return info;
}

domain::Result<LogEvent> WorkerSession::shutdown(const WorkerWait& wait)
{
    if (shutdownResult_)
        return shutdownResult_->transform([] { return LogEvent::None; });
    if (calling_)
    {
        return wait.fail(domain::ErrorCode::Busy, "plugin.runtime_provider_call_in_progress");
    }
    if (!channel_open())
    {
        shutdownResult_.emplace();
        return LogEvent::None;
    }
    const auto          command{SessionCommand::Shutdown};
    StartupReply        reply{};
    const WorkerChannel io{*channel_, wait};
    const bool          completed{io.send(command) && io.receive(reply) && wait_for_success(worker_, wait)};
    const auto          cleanup{close()};
    auto                status{wait.check()};
    if (status)
    {
        status = completed ? decode_reply(reply, wait)
                           : wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_failed");
    }
    if (status && (reply.providerVersionSize_ != 0 || !log_matches(reply.log_, LogEvent::Disposed)))
    {
        status = wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_reply_invalid");
    }
    shutdownResult_.emplace(report_cleanup(std::move(status), cleanup));
    return shutdownResult_->transform([&] { return reply.log_; });
}

} /* namespace detail */

core::domain::Result<void>
check_official_plugin_startup(const std::filesystem::path& trustedWorker, std::span<const std::byte> archive,
                              const std::optional<core::plugin::Ed25519PublicKey>& officialKey,
                              const core::domain::OperationContext&                operation)
{
    const detail::WorkerWait wait{
        .operation_   = operation,
        .deadline_    = std::min(operation.deadline_, std::chrono::steady_clock::now() + detail::kLifecycleLimit),
        .deadlineKey_ = "plugin.runtime_startup_deadline"};
    detail::WorkerProcess     worker;
    std::optional<detail::Fd> channel;
    return detail::start_worker(trustedWorker, archive, officialKey, wait, worker, channel);
}

} /* namespace tone_ferry::platform::quickjs */
