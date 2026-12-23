export module ToneFerry.Core.Application:CompositionRoot;

import std;
import :ExecutionDomain;
import :PlaybackCheckpoint;
import :PlayerContract;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::application
{

using Status = domain::Result<void>;

/**
 * @brief Defines platform-neutral lifecycle ports.
 * zh_CN: 不依赖平台类型的生命周期端口；实现者在各服务自己的执行域完成操作。
 */
class ICompositionServices
{
public:
    virtual ~ICompositionServices()             = default;
    [[nodiscard]] virtual Status open_storage() = 0;

    /** en: On Database after storage opens, resolve the startup route. Errors prevent audio admission.
     * zh_CN: 存储打开后在 Database 域解析启动路由。失败时不开放音频准入。 */
    [[nodiscard]] virtual Status resolve_output(audio::DeviceSelection&)
    {
        return {};
    }

    virtual void notify_closing() noexcept = 0;
    /** Runs on Plugin before ordinary work is admitted. */
    [[nodiscard]] virtual Status start_plugin_worker() = 0;

    /**
     * @brief Releases the Provider on Plugin after accepted work drains.
     * zh_CN: 部分启动失败、到期或 dispose 失败时同样释放会话。
     */
    [[nodiscard]] virtual Status stop_plugin_worker(domain::SteadyTimePoint)
    {
        return {};
    }

    /**
     * @brief Drains accepted work before shutdown.
     * zh_CN: 等待插件后台任务及所有 PCM 生产者、在途写入退出，不关闭音频设备和数据库。
     * zh_CN: 启动中途失败也可能调用，返回时不得继续有在途工作。
     * zh_CN: 所有已接收的普通业务操作都须结束并消费终态；返回成功前必须同步最终快照。
     * zh_CN: 即使失败也必须等候在途工作退出；无法确认快照一致性时返回错误，禁止最终保存。
     */
    [[nodiscard]] virtual Status quiesce_work(domain::SteadyTimePoint deadline) noexcept = 0;
    /** Capture on the composition owner. On a timing error, use confirmed state or return an error. */
    [[nodiscard]] virtual domain::Result<PlaybackCheckpoint>
    capture_playback_state(const domain::Result<audio::OutputTiming>& timing, domain::SteadyTimePoint deadline) = 0;
    /** Write the captured value on the same Database thread as open, checkpoint and close. */
    [[nodiscard]] virtual Status save_playback_state(PlaybackCheckpoint      checkpoint,
                                                     domain::SteadyTimePoint deadline) = 0;
    /**
     * @brief Finishes final-save transactions and checkpoints storage.
     * zh_CN: 确认最终保存相关事务结束并执行 checkpoint；调用时已经停止提交新写入。
     */
    [[nodiscard]] virtual Status checkpoint_storage(domain::SteadyTimePoint deadline) = 0;
    /**
     * @brief Closes storage after any open attempt.
     * zh_CN: 在尝试打开数据库后即可安全调用，包括打开失败的情况。
     */
    virtual void close_storage() noexcept = 0;
    /**
     * @brief Releases platform resources last.
     * zh_CN: 最后释放 UI、D-Bus、实例锁等平台资源；无 UI 宿主可为空操作。
     */
    virtual void release_platform() noexcept = 0;
};

class PlaybackCommands;

/** en: Output details captured after opening audio. Contains no persistent route identifier.
 * zh_CN: 音频输出打开后捕获的详情，不包含持久化路由标识。 */
struct OpenAudioOutput
{
    std::string      deviceName_;
    audio::PcmFormat format_;
};

/**
 * @brief Owns the one-shot lifecycle of a headless composition root.
 * zh_CN: 无 UI 的一次性生命周期组合根，拥有注入的后端；不会自动播放。
 * zh_CN: 生命周期与命令均在同一拥有者线程串行调用；后台任务只查询取消令牌。
 */
class CompositionRoot
{
public:
    CompositionRoot(std::unique_ptr<ICompositionServices> services, std::unique_ptr<audio::IAudioOutput> output);
    CompositionRoot(const CompositionRoot&)            = delete;
    CompositionRoot& operator=(const CompositionRoot&) = delete;
    /**
     * @brief Releases resources without persisting playback state.
     * zh_CN: 仅作资源释放兜底，不代替显式 shutdown 的持久化。
     */
    ~CompositionRoot();

    /** en: Start once on the owner thread. Audio opens the selected output before admission.
     * A fixed route never falls back. Open failure unwinds startup and returns the backend error.
     * zh_CN: 由拥有者线程启动一次，Audio 在准入前打开指定输出。固定设备不回退，
     * 打开失败时回收启动资源并返回后端错误。 */
    [[nodiscard]] Status start(audio::PcmFormat format, audio::DeviceSelection selection = {});
    [[nodiscard]] bool accepts_commands() const noexcept;

    /** en: On the owner thread, borrow the device and format captured at successful startup. Null unless
     * running. Does not poll hardware or promise that the device remains connected.
     * zh_CN: 在拥有者线程借用启动成功时捕获的设备及格式。未运行时为空，不查询硬件，也不保证设备仍然连接。 */
    [[nodiscard]] const OpenAudioOutput* opened_audio_output() const noexcept;
    /** en: Owner-thread snapshot of the unique linked sink. Null for closed or unconfirmed routes.
     * zh_CN: 拥有者线程读取唯一已链接输出的快照。已关闭或未确认的路由返回空。 */
    [[nodiscard]] std::shared_ptr<const audio::OutputDeviceView> linked_device() const noexcept;

    /**
     * @brief Executes an admitted command synchronously.
     * zh_CN: 同步执行命令；关闭请求应安排在该命令返回后执行。
     */
    [[nodiscard]] Status dispatch(const std::function<Status()>& command);
    /** Thread-safe submission while the root is alive. Rejection never schedules a completion. */
    [[nodiscard]] Status post(WorkerDomain target, domain::OperationContext context, DomainWork work,
                              DomainCompletion completion);
    /** en: Submit owned work from Plugin to Database. On admission, settle its nonblocking reply exactly
     * once on Database, including cancellation and exceptions, without waiting for owner polling.
     * The reply must not access UI state or block on another lane. Rejection schedules nothing.
     * zh_CN: 从 Plugin 向 Database 提交自有任务。准入后在 Database 域非阻塞应答一次，取消或异常也会应答，
     * 无须等待拥有者轮询。应答不得访问界面状态或等待其他执行域。拒绝时不调度任务和应答。 */
    [[nodiscard]] Status post_database_reply(domain::OperationContext context, DomainWork work, DomainCompletion reply);

    using AudioWork = std::move_only_function<Status(audio::IAudioOutput&, audio::PcmFormat,
                                                     const domain::OperationContext&, std::stop_token)>;
    /** en: Queue work on Audio. Borrow output and views only inside the callback. AudioDeviceUnavailable
     * releases a fixed output. The next job must reopen the same route and format or fail before work runs.
     * zh_CN: 在 Audio 域排队，仅在回调内借用输出和视图。设备不可用时释放固定输出，
     * 下一任务须按原路由和格式重开，失败时不执行工作回调。 */
    [[nodiscard]] Status post_audio(domain::OperationContext context, AudioWork work, DomainCompletion completion);
    /** Owner thread only. Waits only while an accepted operation has an outstanding result. */
    [[nodiscard]] bool deliver_one(bool wait = false);
    /**
     * @brief Returns a read-only view of root cancellation.
     * zh_CN: 共享只读根取消状态；调用方不得取消其他后台任务。
     */
    [[nodiscard]] domain::CancellationView work_cancellation() const noexcept;
    /**
     * @brief Shuts down services in order and retains the first outcome.
     * zh_CN: 关闭命令入口并执行有序关停；结构化错误不阻止清理，重复调用重放首次结果。
     * zh_CN: 意外异常会触发资源释放，并在后续关闭调用中重新抛出。
     */
    [[nodiscard]] Status shutdown();
    /**
     * @brief Shuts down using one absolute deadline.
     * zh_CN: 所有关闭阶段共享同一个绝对截止时间；必要的资源清理仍可能超过该时间。
     */
    [[nodiscard]] Status shutdown(domain::SteadyTimePoint deadline);

private:
    friend class PlaybackCommands;

    enum class State : std::uint8_t
    {
        Created,
        Starting,
        Running,
        Closing,
        Closed
    };

    struct PendingSelection
    {
        const PlayerService& player_;
        PlaybackSnapshot     before_;
    };

    [[nodiscard]] Status quiesce(bool notify, domain::SteadyTimePoint deadline) noexcept;
    [[nodiscard]] Status stop_plugins(domain::SteadyTimePoint deadline);
    void close_output() noexcept;
    void release_resources(domain::SteadyTimePoint deadline) noexcept;
    void abandon() noexcept;

    std::unique_ptr<ICompositionServices> services_;
    std::unique_ptr<audio::IAudioOutput>  output_;
    ExecutionWorkers                      workers_;
    OpenAudioOutput                       openedAudio_{};
    audio::DeviceSelection                route_{};
    bool                                  reopenOutput_{};
    std::optional<PendingSelection>       pendingSelection_{};
    domain::CancellationToken             cancellation_;
    Status                                shutdownResult_{};
    std::exception_ptr                    shutdownException_;
    State                                 state_{State::Created};
    bool                                  storageAttempted_{};
    bool                                  pluginsAttempted_{};
    bool                                  audioAttempted_{};
    bool                                  dispatching_{};
    bool                                  delivering_{};
};

} /* namespace tone_ferry::core::application */
