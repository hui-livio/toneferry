module;

#include <cerrno>
#include <csignal>
#include <poll.h>
#include <sys/socket.h>

module ToneFerry.Platform.QuickJS:WorkerChannel;

import std;
import :StartupProcess;
import ToneFerry.Core.Domain;

namespace tone_ferry::platform::quickjs::detail
{
namespace domain = core::domain;
using Clock      = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr auto        kCancellationPoll  = 5ms;
constexpr std::size_t kChannelChunkBytes = 64U * 1024U;

/** en: Borrow one operation for all waits in a synchronous exchange, including partial transfers.
 * zh_CN: 一次同步交互的所有等待（含分段传输）共用同一借用操作及截止时间。 */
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

[[nodiscard]] Launch wait_for_launch(WorkerProcess& worker, const WorkerWait& wait) noexcept
{
    while (wait.active())
    {
        if (const auto launch = worker.wait_for_launch(std::chrono::milliseconds{wait.poll_timeout()});
            launch != Launch::Pending)
        {
            return launch;
        }
    }
    return Launch::Pending;
}

[[nodiscard]] bool wait_for_success(WorkerProcess& worker, const WorkerWait& wait) noexcept
{
    while (wait.active())
    {
        if (const auto exit = worker.poll_exit(); exit != Exit::Pending)
        {
            return exit == Exit::Success;
        }
        static_cast<void>(::poll(nullptr, 0, wait.poll_timeout()));
    }
    return false;
}

[[nodiscard]] domain::Result<void> report_cleanup(domain::Result<void> result, Cleanup cleanup)
{
    if (result)
    {
        return result;
    }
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

/** en: The caller owns the parent endpoint. Only the child endpoint moves into the launch task.
 * zh_CN: 调用方持有父端，仅将子端移交启动任务。 */
[[nodiscard]] domain::Result<void> launch_worker(const std::filesystem::path& trustedWorker, const WorkerWait& wait,
                                                 WorkerProcess& worker, std::optional<Fd>& channel)
{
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
    Fd childChannel{channels[1]};
    if (auto status = wait.check(); !status)
    {
        return status;
    }
    const auto dispatch = worker.start(trustedWorker.native(), std::move(childChannel));
    if (auto status = wait.check(); !status)
    {
        return report_cleanup(std::move(status), worker.stop());
    }
    if (dispatch == Dispatch::Busy)
    {
        return wait.fail(domain::ErrorCode::Busy, "plugin.runtime_worker_reaper_unavailable");
    }
    if (dispatch == Dispatch::Failed)
    {
        return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_start_failed");
    }
    const auto launch = wait_for_launch(worker, wait);
    if (auto status = wait.check(); !status)
    {
        return report_cleanup(std::move(status), worker.stop());
    }
    if (launch != Launch::Started)
    {
        return wait.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_worker_start_failed");
    }

    return {};
}

/** en: Synchronously borrow a live descriptor and wait budget. A partial frame cannot be retried.
 * zh_CN: 同步借用有效描述符与等待预算。帧传输中断后不得重试。 */
class WorkerChannel
{
public:
    WorkerChannel(const Fd& channel, const WorkerWait& wait) noexcept : channel_{channel}, wait_{wait}
    {
    }

    template <typename T>
        requires std::is_trivially_copyable_v<T>
    [[nodiscard]] bool send(const T& message) const noexcept
    {
        return send_bytes(std::as_bytes(std::span{&message, 1}));
    }

    template <typename T>
        requires std::is_trivially_copyable_v<T>
    [[nodiscard]] bool receive(T& message) const noexcept
    {
        return receive_bytes(std::as_writable_bytes(std::span{&message, 1}));
    }

    [[nodiscard]] bool send_bytes(std::span<const std::byte> bytes) const noexcept
    {
        return transfer(bytes, POLLOUT, [](int fd, const std::byte* data, std::size_t size) noexcept {
            return ::send(fd, data, size, MSG_DONTWAIT | MSG_NOSIGNAL);
        });
    }

    [[nodiscard]] bool receive_bytes(std::span<std::byte> bytes) const noexcept
    {
        return transfer(bytes, POLLIN, [](int fd, std::byte* data, std::size_t size) noexcept {
            return ::recv(fd, data, size, MSG_DONTWAIT);
        });
    }

private:
    /* en: Limit each nonblocking step so backpressure cannot bypass cancellation or renew the deadline.
       zh_CN: 限制每次非阻塞传输的大小，避免背压绕过取消检查或延长截止时间。 */
    template <typename Byte, typename Io>
    [[nodiscard]] bool transfer(std::span<Byte> remaining, short event, Io io) const noexcept
    {
        const int channel{channel_.get()};
        while (!remaining.empty() && wait_.active())
        {
            pollfd     descriptor{.fd = channel, .events = event, .revents = 0};
            const auto ready = ::poll(&descriptor, 1, wait_.poll_timeout());
            if ((ready < 0 && errno == EINTR) || ready == 0)
            {
                continue;
            }
            if (ready < 0 || (descriptor.revents & POLLNVAL) != 0 || !wait_.active())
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

    const Fd&         channel_;
    const WorkerWait& wait_;
};
} /* namespace tone_ferry::platform::quickjs::detail */
