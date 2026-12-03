#pragma once

#include <chrono>
#include <memory>
#include <string>
#include <sys/types.h>
#include <unistd.h>
#include <utility>

namespace toneferry::platform::quickjs::detail {

class Fd {
public:
    explicit Fd(int fd) noexcept : fd_(fd) {}
    Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    Fd(const Fd&)            = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { close(); }
    [[nodiscard]] int get() const noexcept { return fd_; }
    void close() noexcept {
        if (fd_ >= 0) {
            static_cast<void>(::close(std::exchange(fd_, -1)));
        }
    }

private:
    int fd_;
};

enum class Dispatch { Dispatched, Busy, Failed };
enum class Launch { Pending, Started, Failed };
enum class Exit { Pending, Success, Failed };
enum class Cleanup { Done, PendingLaunch, PendingReap, SignalFailed };

class WorkerProcess {
public:
    WorkerProcess()                                = default;
    WorkerProcess(const WorkerProcess&)            = delete;
    WorkerProcess& operator=(const WorkerProcess&) = delete;
    ~WorkerProcess();

    [[nodiscard]] Dispatch start(const std::string& executable, Fd channel);
    [[nodiscard]] Launch waitForLaunch(std::chrono::milliseconds interval) noexcept;
    [[nodiscard]] Exit pollExit() noexcept;
    [[nodiscard]] Cleanup stop() noexcept;

private:
    struct LaunchTask;
    void finish(bool needsReap) noexcept;

    std::shared_ptr<LaunchTask> task_;
    pid_t                       pid_ = -1;
};

}  // namespace toneferry::platform::quickjs::detail
