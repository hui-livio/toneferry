#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <unistd.h>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.QuickJS.Protocol;
import ToneFerry.Platform.QuickJS.Worker;

namespace
{

namespace plugin = tone_ferry::core::plugin;
using namespace tone_ferry::platform::quickjs::detail;

bool read_exactly(std::span<std::byte> buffer) noexcept
{
    while (!buffer.empty())
    {
        const auto size = recv(STDIN_FILENO, buffer.data(), buffer.size(), 0);
        if (size < 0 && errno == EINTR)
        {
            continue;
        }
        if (size <= 0)
        {
            return false;
        }
        buffer = buffer.subspan(static_cast<std::size_t>(size));
    }
    return true;
}

bool write_exactly(std::span<const std::byte> buffer) noexcept
{
    while (!buffer.empty())
    {
        const auto size = send(STDIN_FILENO, buffer.data(), buffer.size(), MSG_NOSIGNAL);
        if (size < 0 && errno == EINTR)
        {
            continue;
        }
        if (size <= 0)
        {
            return false;
        }
        buffer = buffer.subspan(static_cast<std::size_t>(size));
    }
    return true;
}

int run_worker()
{
    /* 宿主异常退出时，子进程也应终止，即使正在执行阻塞的原生调用。 */
    if (::prctl(PR_SET_PDEATHSIG, static_cast<unsigned long>(SIGKILL), 0UL, 0UL, 0UL) != 0)
    {
        return EXIT_FAILURE;
    }
    StartupRequest request{};
    if (!read_exactly(std::as_writable_bytes(std::span{&request, 1})) || request.version_ != kStartupProtocolVersion ||
        request.parentPid_ != static_cast<std::uint32_t>(::getppid()) || request.archiveSize_ == 0 ||
        request.archiveSize_ > plugin::kOfficialPluginArchiveMaxBytes ||
        (request.mode_ != StartupMode::Check && request.mode_ != StartupMode::Session))
    {
        return EXIT_FAILURE;
    }
    std::vector<std::byte> archive(request.archiveSize_);
    if (!read_exactly(archive))
    {
        return EXIT_FAILURE;
    }
    const SessionIo io{.read_ = read_exactly, .write_ = write_exactly};
    LogEvent        finalLog{};
    const auto      status{run_official_plugin(std::move(archive), request.key_,
                                               request.mode_ == StartupMode::Session ? &io : nullptr, finalLog)};
    auto            reply{encode_reply(status)};
    if (status)
    {
        reply.log_ = finalLog;
    }
    return write_exactly(std::as_bytes(std::span{&reply, 1})) ? EXIT_SUCCESS : EXIT_FAILURE;
}

} /* namespace */

int main()
{
    try
    {
        return run_worker();
    }
    catch (...)
    {
        return EXIT_FAILURE;
    }
}
