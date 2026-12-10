module;

#include <sys/types.h>
#include <unistd.h>

module ToneFerry.Platform.QuickJS:StartupProcess;

import std;

namespace tone_ferry::platform::quickjs::detail
{

/**
 * @brief Owns a POSIX file descriptor.
 * zh_CN: 描述符只可转移所有权，不可复制；关闭或销毁后不再持有描述符。
 */
class Fd
{
public:
    explicit Fd(int fd) noexcept : fd_(fd)
    {
    }

    Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1))
    {
    }

    Fd(const Fd&)            = delete;
    Fd& operator=(const Fd&) = delete;

    ~Fd()
    {
        close();
    }

    [[nodiscard]] int get() const noexcept
    {
        return fd_;
    }

    void close() noexcept
    {
        if (fd_ >= 0)
        {
            static_cast<void>(::close(std::exchange(fd_, -1)));
        }
    }

private:
    int fd_;
};

enum class Dispatch
{
    Dispatched,
    Busy,
    Failed
};
enum class Launch
{
    Pending,
    Started,
    Failed
};
enum class Exit
{
    Pending,
    Success,
    Failed
};
enum class Cleanup
{
    Done,
    PendingLaunch,
    PendingReap,
    SignalFailed
};

/**
 * @brief Supervises the startup worker process.
 * zh_CN: 在有容量限制的后台监督器中创建进程，并在调用方无法等待退出时安排延后回收。
 */
class WorkerProcess
{
public:
    WorkerProcess()                                = default;
    WorkerProcess(const WorkerProcess&)            = delete;
    WorkerProcess& operator=(const WorkerProcess&) = delete;
    ~WorkerProcess();

    [[nodiscard]] Dispatch start(const std::string& executable, Fd channel);
    [[nodiscard]] Launch wait_for_launch(std::chrono::milliseconds interval) noexcept;
    [[nodiscard]] Exit poll_exit() noexcept;
    /**
     * @brief Requests termination without waiting for process exit.
     * zh_CN: 可能放弃尚未完成的启动，或把已启动但尚未退出的子进程交给后台回收。
     */
    [[nodiscard]] Cleanup stop() noexcept;

private:
    struct LaunchTask;
    void finish(bool needsReap) noexcept;

    std::shared_ptr<LaunchTask> task_;
    pid_t                       pid_ = -1;
};

} /* namespace tone_ferry::platform::quickjs::detail */
