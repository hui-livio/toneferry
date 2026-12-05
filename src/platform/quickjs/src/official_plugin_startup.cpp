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

namespace tone_ferry::platform::quickjs {
namespace {

namespace domain = core::domain;
namespace plugin = core::plugin;
using Clock      = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr auto        kLifecycleLimit    = 5s;
constexpr auto        kCancellationPoll  = 5ms;
constexpr std::size_t kChannelChunkBytes = 64U * 1024U;

struct WorkerWait {
    const domain::OperationContext& operation_;
    domain::SteadyTimePoint         deadline_;
    std::string_view                deadlineKey_;

    [[nodiscard]] bool active() const noexcept {
        return !operation_.cancellation_.is_cancelled() && Clock::now() < deadline_;
    }

    [[nodiscard]] std::unexpected<domain::ServiceError> fail(domain::ErrorCode code, std::string_view key) const {
        return std::unexpected(domain::ServiceError{
            .code_        = code,
            .messageKey_  = std::string{key},
            .provider_    = operation_.provider_,
            .operation_   = operation_.operationId_,
            .safeDetails_ = {},
        });
    }

    [[nodiscard]] domain::Result<void> check() const {
        const auto now = Clock::now();
        if (auto status = operation_.check_active(now); !status) {
            return status;
        }
        if (now >= deadline_) {
            return fail(domain::ErrorCode::DeadlineExceeded, deadlineKey_);
        }
        return {};
    }

    [[nodiscard]] int poll_timeout() const noexcept {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline_ - Clock::now());
        return static_cast<int>(std::clamp(left, 0ms, kCancellationPoll).count());
    }
};

[[nodiscard]] detail::Launch wait_for_launch(detail::WorkerProcess& worker, const WorkerWait& wait) noexcept {
    while (wait.active()) {
        if (const auto launch = worker.wait_for_launch(std::chrono::milliseconds{wait.poll_timeout()});
            launch != detail::Launch::Pending) {
            return launch;
        }
    }
    return detail::Launch::Pending;
}

[[nodiscard]] bool wait_for_success(detail::WorkerProcess& worker, const WorkerWait& wait) noexcept {
    while (wait.active()) {
        if (const auto exit = worker.poll_exit(); exit != detail::Exit::Pending) {
            return exit == detail::Exit::Success;
        }
        static_cast<void>(::poll(nullptr, 0, wait.poll_timeout()));
    }
    return false;
}

[[nodiscard]] domain::Result<void> report_cleanup(domain::Result<void> result, detail::Cleanup cleanup) {
    if (result) {
        return result;
    }
    using detail::Cleanup;
    switch (cleanup) {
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
                            Io io) noexcept {
    std::span<Byte> remaining = data;
    while (!remaining.empty() && wait.active()) {
        pollfd     descriptor{.fd = channel, .events = event, .revents = 0};
        const auto ready = ::poll(&descriptor, 1, wait.poll_timeout());
        if ((ready < 0 && errno == EINTR) || ready == 0) {
            continue;
        }
        if (ready < 0 || (descriptor.revents & POLLNVAL) != 0 || !wait.active()) {
            return false;
        }
        const auto size = io(channel, remaining.data(), std::min(remaining.size(), kChannelChunkBytes));
        if (size < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            continue;
        }
        if (size <= 0) {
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
                  detail::StartupMode mode, const WorkerWait& wait) {
    const detail::StartupRequest request{.version_     = detail::kStartupProtocolVersion,
                                         .archiveSize_ = static_cast<std::uint32_t>(archive.size()),
                                         .parentPid_   = static_cast<std::uint32_t>(::getpid()),
                                         .mode_        = mode,
                                         .key_         = key};
    return transfer(channel, std::as_bytes(std::span{&request, 1}), POLLOUT, wait, kSend) &&
           transfer(channel, archive, POLLOUT, wait, kSend);
}

std::optional<domain::ErrorCode> decode_status(detail::StartupStatus status) noexcept {
    switch (status) {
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

domain::Result<void> decode_reply(const detail::StartupReply& reply, const WorkerWait& wait) {
    const auto             end = std::ranges::find(reply.messageKey_, '\0');
    const std::string_view key{reply.messageKey_.data(), static_cast<std::size_t>(end - reply.messageKey_.begin())};
    if (reply.version_ == detail::kStartupProtocolVersion && end != reply.messageKey_.end()) {
        if (reply.status_ == detail::StartupStatus::Ok && key.empty()) {
            return {};
        }
        const auto isKeyChar = [](char c) { return (c >= 'a' && c <= 'z') || c == '_' || c == '.'; };
        if (const auto code = decode_status(reply.status_);
            code && key.starts_with("plugin.") && std::ranges::all_of(key, isKeyChar)) {
            return wait.fail(*code, key);
        }
    }
    return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_reply_invalid");
}

domain::Result<void> start_worker(const std::filesystem::path& trustedWorker, std::span<const std::byte> archive,
                                  const std::optional<plugin::Ed25519PublicKey>& officialKey, detail::StartupMode mode,
                                  const WorkerWait& wait, detail::WorkerProcess& worker,
                                  std::optional<detail::Fd>& channel) {
    if (auto status = wait.check(); !status) {
        return status;
    }
    if (!officialKey) {
        return wait.fail(domain::ErrorCode::IntegrityFailure, "plugin.official_key_unconfigured");
    }
    if (archive.empty() || archive.size() > plugin::kOfficialPluginArchiveMaxBytes) {
        return wait.fail(domain::ErrorCode::IntegrityFailure, "plugin.package_size_invalid");
    }
    if (!trustedWorker.is_absolute() || trustedWorker.native().contains('\0')) {
        return wait.fail(domain::ErrorCode::InvalidArgument, "plugin.runtime_worker_path_invalid");
    }

    struct sigaction disposition{};
    if (::sigaction(SIGCHLD, nullptr, &disposition) != 0 || (disposition.sa_flags & SA_NOCLDWAIT) != 0 ||
        ((disposition.sa_flags & SA_SIGINFO) == 0 && disposition.sa_handler == SIG_IGN)) {
        return wait.fail(domain::ErrorCode::InvalidState, "plugin.runtime_worker_reaping_unavailable");
    }
    std::array<int, 2> channels{};
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, channels.data()) != 0) {
        return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_channel_failed");
    }
    channel.emplace(channels[0]);
    detail::Fd childChannel{channels[1]};
    if (auto status = wait.check(); !status) {
        return status;
    }
    const auto dispatch = worker.start(trustedWorker.native(), std::move(childChannel));
    if (auto status = wait.check(); !status) {
        return report_cleanup(std::move(status), worker.stop());
    }
    if (dispatch == detail::Dispatch::Busy) {
        return wait.fail(domain::ErrorCode::Busy, "plugin.runtime_worker_reaper_unavailable");
    }
    if (dispatch == detail::Dispatch::Failed) {
        return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_start_failed");
    }
    const auto launch = wait_for_launch(worker, wait);
    if (auto status = wait.check(); !status) {
        return report_cleanup(std::move(status), worker.stop());
    }
    if (launch != detail::Launch::Started) {
        return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_start_failed");
    }

    detail::StartupReply reply{};
    const bool           completed{
        send_request(channel->get(), archive, *officialKey, mode, wait) &&
        transfer(channel->get(), std::as_writable_bytes(std::span{&reply, 1}), POLLIN, wait, kReceive) &&
        (mode == detail::StartupMode::Session || wait_for_success(worker, wait))};
    if (auto status = wait.check(); !status) {
        return report_cleanup(std::move(status), worker.stop());
    }
    if (!completed) {
        return report_cleanup(wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_failed"),
                              worker.stop());
    }
    auto status{decode_reply(reply, wait)};
    if (!status && mode == detail::StartupMode::Session) {
        /* 初始化失败时，Worker 写完错误后自行退出。 */
        if (!wait_for_success(worker, wait)) {
            return report_cleanup(std::move(status), worker.stop());
        }
    }
    return status;
}

} /* namespace */

domain::Result<void> check_official_plugin_startup(const std::filesystem::path&                   trustedWorker,
                                                   std::span<const std::byte>                     archive,
                                                   const std::optional<plugin::Ed25519PublicKey>& officialKey,
                                                   const domain::OperationContext&                operation) {
    const WorkerWait          wait{.operation_   = operation,
                                   .deadline_    = std::min(operation.deadline_, Clock::now() + kLifecycleLimit),
                                   .deadlineKey_ = "plugin.runtime_startup_deadline"};
    detail::WorkerProcess     worker;
    std::optional<detail::Fd> channel;
    return start_worker(trustedWorker, archive, officialKey, detail::StartupMode::Check, wait, worker, channel);
}

struct LocalProviderSession::State {
    detail::WorkerProcess               worker_;
    std::optional<detail::Fd>           channel_;
    std::optional<domain::Result<void>> shutdownResult_;
};

LocalProviderSession::LocalProviderSession() : state_{std::make_unique<State>()} {}
LocalProviderSession::~LocalProviderSession() = default;

domain::Result<std::unique_ptr<LocalProviderSession>>
LocalProviderSession::start(const std::filesystem::path& trustedWorker, std::span<const std::byte> archive,
                            const std::optional<plugin::Ed25519PublicKey>& officialKey,
                            const domain::OperationContext&                operation) {
    const WorkerWait wait{.operation_   = operation,
                          .deadline_    = std::min(operation.deadline_, Clock::now() + kLifecycleLimit),
                          .deadlineKey_ = "plugin.runtime_startup_deadline"};
    std::unique_ptr<LocalProviderSession> session{new LocalProviderSession};
    auto&                                 state{*session->state_};
    if (auto status{start_worker(trustedWorker, archive, officialKey, detail::StartupMode::Session, wait, state.worker_,
                                 state.channel_)};
        !status) {
        return std::unexpected(std::move(status.error()));
    }
    return session;
}

domain::Result<void> LocalProviderSession::shutdown(const domain::OperationContext& operation) {
    auto& state{*state_};
    if (state.shutdownResult_) {
        return *state.shutdownResult_;
    }

    const WorkerWait     wait{.operation_   = operation,
                              .deadline_    = std::min(operation.deadline_, Clock::now() + kLifecycleLimit),
                              .deadlineKey_ = "plugin.runtime_shutdown_deadline"};
    const auto           command{detail::SessionCommand::Shutdown};
    detail::StartupReply reply{};
    const int            channel{state.channel_->get()};
    const bool completed{transfer(channel, std::as_bytes(std::span{&command, 1}), POLLOUT, wait, kSend) &&
                         transfer(channel, std::as_writable_bytes(std::span{&reply, 1}), POLLIN, wait, kReceive) &&
                         wait_for_success(state.worker_, wait)};
    state.channel_->close();
    const auto cleanup{state.worker_.stop()};
    auto       status{wait.check()};
    if (status) {
        status = completed ? decode_reply(reply, wait)
                           : wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_failed");
    }
    state.shutdownResult_.emplace(report_cleanup(std::move(status), cleanup));
    return *state.shutdownResult_;
}

} /* namespace tone_ferry::platform::quickjs */
