#include "toneferry/platform/quickjs/detail/startup_process.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <fcntl.h>
#include <mutex>
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>

namespace toneferry::platform::quickjs::detail {
namespace {

// A stuck spawn or a child we cannot terminate occupies one slot until cleanup completes.
constexpr unsigned              capacity = 8;
constinit std::atomic<unsigned> activeSupervisors{0};

class Slot {
public:
    Slot() noexcept : held_(activeSupervisors.fetch_add(1) < capacity) {
        if (!held_) {
            activeSupervisors.fetch_sub(1);
        }
    }
    Slot(const Slot&)            = delete;
    Slot& operator=(const Slot&) = delete;
    ~Slot() {
        if (held_) {
            activeSupervisors.fetch_sub(1);
        }
    }
    [[nodiscard]] bool held() const noexcept { return held_; }

private:
    bool held_;
};

class SpawnActions {
public:
    SpawnActions() noexcept : ready_(::posix_spawn_file_actions_init(&actions_) == 0) {}
    SpawnActions(const SpawnActions&)            = delete;
    SpawnActions& operator=(const SpawnActions&) = delete;
    ~SpawnActions() {
        if (ready_) {
            ::posix_spawn_file_actions_destroy(&actions_);
        }
    }
    [[nodiscard]] posix_spawn_file_actions_t* forChannel(int channel) noexcept {
        if (!ready_ || ::posix_spawn_file_actions_adddup2(&actions_, channel, STDIN_FILENO) != 0 ||
            ::posix_spawn_file_actions_addclosefrom_np(&actions_, STDERR_FILENO + 1) != 0 ||
            ::posix_spawn_file_actions_addopen(&actions_, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) != 0) {
            return nullptr;
        }
        return &actions_;
    }

private:
    posix_spawn_file_actions_t actions_{};
    bool                       ready_;
};

[[nodiscard]] pid_t spawnWorker(std::string& executable, int channel) noexcept {
    SpawnActions actions;
    const auto*  fileActions = actions.forChannel(channel);
    if (fileActions == nullptr) {
        return -1;
    }
    const std::array<char*, 2> arguments{executable.data(), nullptr};
    // The worker needs no ambient configuration. Do not read the host's mutable environment.
    const std::array<char*, 1> environment{};
    pid_t                      pid{};
    return ::posix_spawn(&pid, executable.c_str(), fileActions, nullptr, arguments.data(), environment.data()) == 0
               ? pid
               : -1;
}

[[nodiscard]] bool exited(pid_t pid, pid_t waited, int status) noexcept {
    return waited == pid && (WIFEXITED(status) || WIFSIGNALED(status));
}

void reapWorker(pid_t pid) noexcept {
    for (;;) {
        int        status{};
        const auto waited = ::waitpid(pid, &status, 0);
        if (exited(pid, waited, status) || (waited < 0 && errno == ECHILD)) {
            return;
        }
        if (waited < 0 && errno != EINTR) {
            // Do not lose ownership on an unexpected wait failure, or spin if it persists.
            std::this_thread::sleep_for(std::chrono::milliseconds{20});
        }
    }
}

}  // namespace

struct WorkerProcess::LaunchTask {
    enum class Phase { Spawning, Started, Failed, Abandoned, Reap, Done };

    LaunchTask(const std::string& name, Fd socket) : executable(name), channel(std::move(socket)) {}

    static void* supervise(void* opaque) noexcept {
        const std::unique_ptr<std::shared_ptr<LaunchTask>> owner{static_cast<std::shared_ptr<LaunchTask>*>(opaque)};
        auto&                                              task = **owner;
        {
            const std::lock_guard lock{task.mutex};
            if (task.phase == Phase::Abandoned) {
                return nullptr;
            }
        }
        const auto child = spawnWorker(task.executable, task.channel.get());
        task.channel.close();

        std::unique_lock lock{task.mutex};
        if (child <= 0) {
            task.phase = Phase::Failed;
            task.changed.notify_one();
            return nullptr;
        }
        if (task.phase == Phase::Abandoned) {
            // The caller never sent a request and closes its socket on return, so the worker
            // can also exit on EOF if the kill fails. In either case keep ownership until exit.
            lock.unlock();
            static_cast<void>(::kill(child, SIGKILL));
            reapWorker(child);
            return nullptr;
        }
        task.pid   = child;
        task.phase = Phase::Started;
        task.changed.notify_one();
        // Stay alive until cleanup finishes: PDEATHSIG is tied to this spawning thread.
        // Until the caller hands the PID back, only the caller may waitpid() or signal it.
        task.changed.wait(lock, [&task] { return task.phase == Phase::Reap || task.phase == Phase::Done; });
        const bool needsReap = task.phase == Phase::Reap;
        lock.unlock();
        if (needsReap) {
            reapWorker(child);
        }
        return nullptr;
    }

    Slot                    slot;
    std::string             executable;
    Fd                      channel;
    std::mutex              mutex;
    std::condition_variable changed;
    Phase                   phase = Phase::Spawning;
    pid_t                   pid   = -1;
};

WorkerProcess::~WorkerProcess() { static_cast<void>(stop()); }

Dispatch WorkerProcess::start(const std::string& executable, Fd channel) {
    auto task = std::make_shared<LaunchTask>(executable, std::move(channel));
    if (!task->slot.held()) {
        return Dispatch::Busy;
    }
    auto*          owner = new std::shared_ptr<LaunchTask>{task};
    pthread_attr_t attributes;
    if (::pthread_attr_init(&attributes) != 0) {
        delete owner;
        return Dispatch::Failed;
    }
    pthread_t  thread{};
    const bool started = ::pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED) == 0 &&
                         ::pthread_create(&thread, &attributes, &LaunchTask::supervise, owner) == 0;
    ::pthread_attr_destroy(&attributes);
    if (!started) {
        delete owner;
        return Dispatch::Failed;
    }
    task_ = std::move(task);
    return Dispatch::Dispatched;
}

Launch WorkerProcess::waitForLaunch(std::chrono::milliseconds interval) noexcept {
    std::unique_lock lock{task_->mutex};
    task_->changed.wait_for(lock, interval, [this] { return task_->phase != LaunchTask::Phase::Spawning; });
    if (task_->phase == LaunchTask::Phase::Started) {
        pid_ = task_->pid;
        return Launch::Started;
    }
    return task_->phase == LaunchTask::Phase::Spawning ? Launch::Pending : Launch::Failed;
}

Exit WorkerProcess::pollExit() noexcept {
    int        status{};
    const auto waited = ::waitpid(pid_, &status, WNOHANG);
    if (waited < 0 && errno == ECHILD) {
        finish(false);
        return Exit::Failed;
    }
    if (!exited(pid_, waited, status)) {
        return Exit::Pending;
    }
    finish(false);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? Exit::Success : Exit::Failed;
}

Cleanup WorkerProcess::stop() noexcept {
    if (!task_) {
        return Cleanup::Done;
    }
    if (pid_ <= 0) {
        const std::lock_guard lock{task_->mutex};
        if (task_->phase == LaunchTask::Phase::Spawning) {
            task_->phase = LaunchTask::Phase::Abandoned;
            return Cleanup::PendingLaunch;
        }
        if (task_->phase != LaunchTask::Phase::Started) {
            return Cleanup::Done;
        }
        pid_ = task_->pid;
    }
    if (pollExit() != Exit::Pending) {
        return Cleanup::Done;
    }
    const int  signalError = ::kill(pid_, SIGKILL) == 0 ? 0 : errno;
    const bool pending     = pollExit() == Exit::Pending;
    if (pending) {
        finish(true);
    }
    if (signalError != 0 && signalError != ESRCH) {
        return Cleanup::SignalFailed;
    }
    return pending ? Cleanup::PendingReap : Cleanup::Done;
}

void WorkerProcess::finish(bool needsReap) noexcept {
    auto task = std::move(task_);
    pid_      = -1;
    {
        const std::lock_guard lock{task->mutex};
        task->phase = needsReap ? LaunchTask::Phase::Reap : LaunchTask::Phase::Done;
    }
    task->changed.notify_one();
}

}  // namespace toneferry::platform::quickjs::detail
