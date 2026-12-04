#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <unistd.h>

import std;
import toneferry.core.domain;
import toneferry.core.plugin;
import toneferry.platform.quickjs.protocol;
import toneferry.platform.quickjs.worker;

namespace {

namespace domain = toneferry::core::domain;
namespace plugin = toneferry::core::plugin;
using namespace toneferry::platform::quickjs::detail;

bool readExactly(std::span<std::byte> buffer) noexcept {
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

bool sendReply(const StartupReply& reply) noexcept {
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

StartupStatus encodeStatus(domain::ErrorCode code) noexcept {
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

int runWorker() {
    // A host that exits without its normal SIGKILL/reap path must not leave a native JS call running.
    if (::prctl(PR_SET_PDEATHSIG, static_cast<unsigned long>(SIGKILL), 0UL, 0UL, 0UL) != 0) {
        return EXIT_FAILURE;
    }
    StartupRequest request{};
    if (!readExactly(std::as_writable_bytes(std::span{&request, 1})) || request.version != startupProtocolVersion ||
        request.parentPid != static_cast<std::uint32_t>(::getppid()) || request.archiveSize == 0 ||
        request.archiveSize > plugin::officialPluginArchiveMaxBytes) {
        return EXIT_FAILURE;
    }
    std::vector<std::byte> archive(request.archiveSize);
    if (!readExactly(archive)) {
        return EXIT_FAILURE;
    }
    StartupReply reply{.version = startupProtocolVersion, .status = StartupStatus::Ok};
    if (auto status = runOfficialPluginStartup(archive, request.key); !status) {
        const auto& error = status.error();
        if (error.messageKey.size() >= reply.messageKey.size()) {
            return EXIT_FAILURE;
        }
        reply.status = encodeStatus(error.code);
        std::ranges::copy(error.messageKey, reply.messageKey.begin());
    }
    return sendReply(reply) ? EXIT_SUCCESS : EXIT_FAILURE;
}

}  // namespace

int main() {
    try {
        return runWorker();
    } catch (...) {
        return EXIT_FAILURE;
    }
}
