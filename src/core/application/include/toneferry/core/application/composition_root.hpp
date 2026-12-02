#pragma once

#include "toneferry/core/audio/audio_output.hpp"
#include "toneferry/core/domain/operation_context.hpp"

#include <cstdint>
#include <exception>
#include <functional>
#include <memory>

namespace toneferry::core::application {

using Status = domain::Result<void>;

/// 不依赖平台类型的生命周期端口；实现者在各服务自己的执行域完成操作。
/// Platform-neutral lifecycle ports; implementations respect each service's execution domain.
class ICompositionServices {
public:
    virtual ~ICompositionServices()                  = default;
    [[nodiscard]] virtual Status openStorage()       = 0;
    [[nodiscard]] virtual Status startPluginWorker() = 0;
    virtual void notifyClosing() noexcept            = 0;
    /// 等待插件后台任务及所有 PCM 生产者、在途写入退出，不关闭音频设备和数据库。
    /// Joins background work, PCM producers, and in-flight writes without closing audio or storage.
    /// 启动中途失败也可能调用，返回时不得继续有在途工作。
    /// Also valid after partial startup; must not return while work is still in flight.
    /// 所有已接收的普通业务操作都须结束并消费终态；返回成功前必须同步最终快照。
    /// Drain every accepted ordinary operation and consume its terminal result. Success requires snapshot reconciliation.
    /// 即使失败也必须等候在途工作退出；无法确认快照一致性时返回错误，禁止最终保存。
    /// On failure, still join all work. Return an error if snapshot consistency cannot be established.
    [[nodiscard]] virtual Status quiesceWork(domain::SteadyTimePoint deadline) noexcept = 0;
    /// 关闭前的唯一最终状态保存入口；音频和数据库此时均可用。
    /// Saves the final snapshot while audio timing and storage are still available.
    [[nodiscard]] virtual Status savePlaybackState(const audio::IAudioOutput& output,
                                                   domain::SteadyTimePoint    deadline) = 0;
    /// 确认最终保存相关事务结束并执行 checkpoint；调用时已经停止提交新写入。
    /// Completes final-save transactions (if any) and checkpoints after write admission has closed.
    [[nodiscard]] virtual Status checkpointStorage(domain::SteadyTimePoint deadline) = 0;
    /// 在尝试打开数据库后即可安全调用，包括打开失败的情况。
    /// Safe after any open attempt, including failure.
    virtual void closeStorage() noexcept = 0;
    /// 最后释放 UI、D-Bus、实例锁等平台资源；无 UI 宿主可为空操作。
    /// Releases platform resources last, including the instance lock; may be a no-op headlessly.
    virtual void releasePlatform() noexcept = 0;
};

/// 无 UI 的一次性生命周期组合根，拥有注入的后端；不会自动播放。
/// One-shot headless lifecycle root owning injected backends; it does not autoplay.
/// 生命周期与命令均在同一拥有者线程串行调用；后台任务只查询取消令牌。
/// Calls are serialized on one owner thread; background work only polls cancellation.
class CompositionRoot {
public:
    CompositionRoot(std::unique_ptr<ICompositionServices> services, std::unique_ptr<audio::IAudioOutput> output);
    CompositionRoot(const CompositionRoot&)            = delete;
    CompositionRoot& operator=(const CompositionRoot&) = delete;
    /// 仅作资源释放兜底，不代替显式 shutdown 的持久化。
    /// Emergency resource cleanup only; explicit shutdown is required for persistence.
    ~CompositionRoot();

    [[nodiscard]] Status start(audio::PcmFormat format);
    [[nodiscard]] bool acceptsCommands() const noexcept;
    /// 同步执行命令；关闭请求应安排在该命令返回后执行。
    /// Runs a command synchronously; schedule shutdown after the command returns.
    [[nodiscard]] Status dispatch(const std::function<Status()>& command);
    /// 共享只读根取消状态；调用方不得取消其他后台任务。
    /// Observes root cancellation without granting authority over other work.
    [[nodiscard]] domain::CancellationView workCancellation() const noexcept;
    /// 关闭命令入口并执行有序关停；结构化错误不阻止清理，重复调用重放首次结果。
    /// Shuts down in order despite status errors; repeated calls replay the first outcome.
    /// 意外异常会触发资源释放，并在后续关闭调用中重新抛出。
    /// Unexpected exceptions trigger resource release and are rethrown on later shutdown calls.
    [[nodiscard]] Status shutdown();
    /// Shares one absolute deadline across all shutdown stages. Required teardown may outlast it.
    [[nodiscard]] Status shutdown(domain::SteadyTimePoint deadline);

private:
    enum class State : std::uint8_t { Created, Starting, Running, Closing, Closed };

    [[nodiscard]] Status quiesce(bool notify, domain::SteadyTimePoint deadline) noexcept;
    void closeOutput() noexcept;
    void releaseResources() noexcept;
    void abandon() noexcept;

    std::unique_ptr<ICompositionServices> services_;
    std::unique_ptr<audio::IAudioOutput>  output_;
    domain::CancellationToken             cancellation_;
    Status                                shutdownResult_{};
    std::exception_ptr                    shutdownException_;
    State                                 state_            = State::Created;
    bool                                  storageAttempted_ = false;
    bool                                  pluginsAttempted_ = false;
    bool                                  audioAttempted_   = false;
    bool                                  dispatching_      = false;
};

}  // namespace toneferry::core::application
