#include "toneferry/platform/quickjs/official_plugin_startup.hpp"

#include "toneferry/platform/quickjs/detail/startup_process.hpp"
#include "toneferry/platform/quickjs/detail/startup_worker.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <utility>

namespace toneferry::platform::quickjs {
namespace {

namespace domain = core::domain;
namespace plugin = core::plugin;
using Clock      = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr auto        startupLimit      = 5s;
constexpr auto        cancellationPoll  = 5ms;
constexpr std::size_t channelChunkBytes = 64U * 1024U;

struct StartupWait {
    const domain::OperationContext& operation;
    domain::SteadyTimePoint         deadline;

    [[nodiscard]] bool active() const noexcept {
        return !operation.cancellation.isCancelled() && Clock::now() < deadline;
    }

    [[nodiscard]] std::unexpected<domain::ServiceError> fail(domain::ErrorCode code, std::string_view key) const {
        return std::unexpected(domain::ServiceError{
            .code        = code,
            .messageKey  = std::string{key},
            .provider    = operation.provider,
            .operation   = operation.operationId,
            .safeDetails = {},
        });
    }

    [[nodiscard]] domain::Result<void> check() const {
        const auto now = Clock::now();
        if (auto status = operation.checkActive(now); !status) {
            return status;
        }
        if (now >= deadline) {
            return fail(domain::ErrorCode::DeadlineExceeded, "plugin.runtime_startup_deadline");
        }
        return {};
    }

    [[nodiscard]] int pollTimeout() const noexcept {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
        return static_cast<int>(std::clamp(left, 0ms, cancellationPoll).count());
    }
};

[[nodiscard]] detail::Launch waitForLaunch(detail::WorkerProcess& worker, const StartupWait& wait) noexcept {
    while (wait.active()) {
        if (const auto launch = worker.waitForLaunch(std::chrono::milliseconds{wait.pollTimeout()});
            launch != detail::Launch::Pending) {
            return launch;
        }
    }
    return detail::Launch::Pending;
}

[[nodiscard]] bool waitForSuccess(detail::WorkerProcess& worker, const StartupWait& wait) noexcept {
    while (wait.active()) {
        if (const auto exit = worker.pollExit(); exit != detail::Exit::Pending) {
            return exit == detail::Exit::Success;
        }
        static_cast<void>(::poll(nullptr, 0, wait.pollTimeout()));
    }
    return false;
}

[[nodiscard]] domain::Result<void> reportCleanup(domain::Result<void> result, detail::Cleanup cleanup) {
    if (result) {
        return result;
    }
    using detail::Cleanup;
    switch (cleanup) {
    case Cleanup::PendingLaunch:
        result.error().safeDetails.emplace("workerCleanup", "pending_launch");
        break;
    case Cleanup::PendingReap:
        result.error().safeDetails.emplace("workerCleanup", "pending_reap");
        break;
    case Cleanup::SignalFailed:
        result.error().safeDetails.emplace("workerCleanup", "signal_failed");
        break;
    case Cleanup::Done:
        break;
    }
    return result;
}

template <typename Byte, std::size_t Extent, typename Io>
[[nodiscard]] bool transfer(int channel, std::span<Byte, Extent> data, short event, const StartupWait& wait,
                            Io io) noexcept {
    std::span<Byte> remaining = data;
    while (!remaining.empty() && wait.active()) {
        pollfd     descriptor{.fd = channel, .events = event, .revents = 0};
        const auto ready = ::poll(&descriptor, 1, wait.pollTimeout());
        if ((ready < 0 && errno == EINTR) || ready == 0) {
            continue;
        }
        if (ready < 0 || (descriptor.revents & POLLNVAL) != 0 || !wait.active()) {
            return false;
        }
        const auto size = io(channel, remaining.data(), std::min(remaining.size(), channelChunkBytes));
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

bool sendRequest(int channel, std::span<const std::byte> archive, const plugin::Ed25519PublicKey& key,
                 const StartupWait& wait) {
    const detail::StartupRequest request{.version     = detail::startupProtocolVersion,
                                         .archiveSize = static_cast<std::uint32_t>(archive.size()),
                                         .parentPid   = static_cast<std::uint32_t>(::getpid()),
                                         .key         = key};
    const auto                   send = [](int fd, const std::byte* data, std::size_t size) noexcept {
        return ::send(fd, data, size, MSG_DONTWAIT | MSG_NOSIGNAL);
    };
    return transfer(channel, std::as_bytes(std::span{&request, 1}), POLLOUT, wait, send) &&
           transfer(channel, archive, POLLOUT, wait, send);
}

std::optional<domain::ErrorCode> decodeStatus(detail::StartupStatus status) noexcept {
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

domain::Result<void> decodeReply(const detail::StartupReply& reply, const StartupWait& wait) {
    const auto             end = std::ranges::find(reply.messageKey, '\0');
    const std::string_view key{reply.messageKey.data(), static_cast<std::size_t>(end - reply.messageKey.begin())};
    if (reply.version == detail::startupProtocolVersion && end != reply.messageKey.end()) {
        if (reply.status == detail::StartupStatus::Ok && key.empty()) {
            return {};
        }
        const auto isKeyChar = [](char c) { return (c >= 'a' && c <= 'z') || c == '_' || c == '.'; };
        if (const auto code = decodeStatus(reply.status);
            code && key.starts_with("plugin.") && std::ranges::all_of(key, isKeyChar)) {
            return wait.fail(*code, key);
        }
    }
    return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_reply_invalid");
}

}  // namespace

domain::Result<void> checkOfficialPluginStartup(const std::filesystem::path&                   trustedWorker,
                                                std::span<const std::byte>                     archive,
                                                const std::optional<plugin::Ed25519PublicKey>& officialKey,
                                                const domain::OperationContext&                operation) {
    const StartupWait wait{.operation = operation,
                           .deadline  = std::min(operation.deadline, Clock::now() + startupLimit)};
    if (auto status = wait.check(); !status) {
        return status;
    }
    if (!officialKey) {
        return wait.fail(domain::ErrorCode::IntegrityFailure, "plugin.official_key_unconfigured");
    }
    if (archive.empty() || archive.size() > plugin::officialPluginArchiveMaxBytes) {
        return wait.fail(domain::ErrorCode::IntegrityFailure, "plugin.package_size_invalid");
    }
    if (!trustedWorker.is_absolute() || trustedWorker.native().find('\0') != std::string::npos) {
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
    const detail::Fd parentChannel{channels[0]};
    detail::Fd       childChannel{channels[1]};
    if (auto status = wait.check(); !status) {
        return status;
    }
    detail::WorkerProcess worker;
    const auto            dispatch = worker.start(trustedWorker.native(), std::move(childChannel));
    if (auto status = wait.check(); !status) {
        return reportCleanup(std::move(status), worker.stop());
    }
    if (dispatch == detail::Dispatch::Busy) {
        return wait.fail(domain::ErrorCode::Busy, "plugin.runtime_worker_reaper_unavailable");
    }
    if (dispatch == detail::Dispatch::Failed) {
        return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_start_failed");
    }
    const auto launch = waitForLaunch(worker, wait);
    if (auto status = wait.check(); !status) {
        return reportCleanup(std::move(status), worker.stop());
    }
    if (launch != detail::Launch::Started) {
        return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_start_failed");
    }

    detail::StartupReply reply{};
    const auto           receive = [](int fd, std::byte* data, std::size_t size) noexcept {
        return ::recv(fd, data, size, MSG_DONTWAIT);
    };
    const bool completed =
        sendRequest(parentChannel.get(), archive, *officialKey, wait) &&
        transfer(parentChannel.get(), std::as_writable_bytes(std::span{&reply, 1}), POLLIN, wait, receive) &&
        waitForSuccess(worker, wait);
    if (auto status = wait.check(); !status) {
        return reportCleanup(std::move(status), worker.stop());
    }
    if (!completed) {
        return reportCleanup(wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_failed"),
                             worker.stop());
    }
    return decodeReply(reply, wait);
}

}  // namespace toneferry::platform::quickjs
