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

namespace {

namespace domain = tone_ferry::core::domain;
namespace plugin = tone_ferry::core::plugin;
using namespace tone_ferry::platform::quickjs::detail;

bool read_exactly(std::span<std::byte> buffer) noexcept {
    while (!buffer.empty()) {
        const auto size = recv(STDIN_FILENO, buffer.data(), buffer.size(), 0);
        if (size < 0 && errno == EINTR) {
            continue;
        }
        if (size <= 0) {
            return false;
        }
        buffer = buffer.subspan(static_cast<std::size_t>(size));
    }
    return true;
}

bool send_reply(const StartupReply& reply) noexcept {
    auto buffer = std::as_bytes(std::span{&reply, 1});
    while (!buffer.empty()) {
        const auto size = send(STDIN_FILENO, buffer.data(), buffer.size(), MSG_NOSIGNAL);
        if (size < 0 && errno == EINTR) {
            continue;
        }
        if (size <= 0) {
            return false;
        }
        buffer = buffer.subspan(static_cast<std::size_t>(size));
    }
    return true;
}

bool await_shutdown() noexcept {
    if (!send_reply({.version_ = kStartupProtocolVersion, .status_ = StartupStatus::Ok})) {
        return false;
    }
    SessionCommand command{};
    return read_exactly(std::as_writable_bytes(std::span{&command, 1})) && command == SessionCommand::Shutdown;
}

StartupStatus encode_status(domain::ErrorCode code) noexcept {
    switch (code) {
    case domain::ErrorCode::IntegrityFailure:
        return StartupStatus::IntegrityFailure;
    case domain::ErrorCode::Unsupported:
        return StartupStatus::Unsupported;
    case domain::ErrorCode::Forbidden:
        return StartupStatus::Forbidden;
    case domain::ErrorCode::InvalidState:
        return StartupStatus::InvalidState;
    default:
        return StartupStatus::PluginFailure;
    }
}

int run_worker() {
    /* 宿主异常退出时，子进程也应终止，即使正在执行阻塞的原生调用。 */
    if (::prctl(PR_SET_PDEATHSIG, static_cast<unsigned long>(SIGKILL), 0UL, 0UL, 0UL) != 0) {
        return EXIT_FAILURE;
    }
    StartupRequest request{};
    if (!read_exactly(std::as_writable_bytes(std::span{&request, 1})) || request.version_ != kStartupProtocolVersion ||
        request.parentPid_ != static_cast<std::uint32_t>(::getppid()) || request.archiveSize_ == 0 ||
        request.archiveSize_ > plugin::kOfficialPluginArchiveMaxBytes ||
        (request.mode_ != StartupMode::Check && request.mode_ != StartupMode::Session)) {
        return EXIT_FAILURE;
    }
    std::vector<std::byte> archive(request.archiveSize_);
    if (!read_exactly(archive)) {
        return EXIT_FAILURE;
    }
    StartupReply reply{.version_ = kStartupProtocolVersion, .status_ = StartupStatus::Ok};
    const auto   wait{request.mode_ == StartupMode::Session ? &await_shutdown : nullptr};
    if (auto status{run_official_plugin(std::move(archive), request.key_, wait)}; !status) {
        const auto& error = status.error();
        if (error.messageKey_.size() >= reply.messageKey_.size()) {
            return EXIT_FAILURE;
        }
        reply.status_ = encode_status(error.code_);
        std::ranges::copy(error.messageKey_, reply.messageKey_.begin());
    }
    return send_reply(reply) ? EXIT_SUCCESS : EXIT_FAILURE;
}

} /* namespace */

int main() {
    try {
        return run_worker();
    } catch (...) {
        return EXIT_FAILURE;
    }
}
