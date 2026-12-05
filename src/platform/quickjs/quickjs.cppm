export module ToneFerry.Platform.QuickJS;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::platform::quickjs {

/**
 * @brief Synchronously checks startup in a one-shot Linux worker.
 * zh_CN: 传入宿主控制的随包启动 Worker 的绝对路径，不接受插件提供的路径。
 * zh_CN: 子进程环境为空，共享库必须在不依赖宿主环境变量的情况下解析。
 * zh_CN: 进程创建与延后回收由有容量上限的后台监督器处理。超时或取消时，调用可在任一阶段提前返回。
 * zh_CN: workerCleanup 可能为 pending_launch、pending_reap 或 signal_failed。
 * zh_CN: 不得让其他线程自动回收这些子进程；这是启动检查，不是通用沙箱。
 */
[[nodiscard]] core::domain::Result<void>
check_official_plugin_startup(const std::filesystem::path& trustedWorker, std::span<const std::byte> archive,
                              const std::optional<core::plugin::Ed25519PublicKey>& officialKey,
                              const core::domain::OperationContext&                operation);

/** Structured diagnostics from an allowlisted event and host-owned context. */
struct ProviderLogEvent {
    std::string_view          event_;
    std::string_view          pluginId_;
    std::string_view          providerId_;
    std::string_view          version_;
    core::domain::OperationId operation_;
};

/** Runs inline on Plugin. Consume borrowed strings during the callback and do not reenter the session. */
using ProviderLogSink = std::move_only_function<void(const ProviderLogEvent&) noexcept>;

/**
 * @brief 持有已验签且完成初始化的本地 Provider 进程。
 * start 使用宿主配置的 Worker 绝对路径和官方公钥。调用方在同一 Plugin 执行域串行调用。
 * 显式关停会在原实例上运行可选的 dispose。析构仅触发进程清理兜底。
 */
class LocalProviderSession {
public:
    [[nodiscard]] static core::domain::Result<std::unique_ptr<LocalProviderSession>>
    start(const std::filesystem::path& trustedWorker, std::span<const std::byte> archive,
          const std::optional<core::plugin::Ed25519PublicKey>& officialKey,
          const core::domain::OperationContext& operation, ProviderLogSink logger = {});

    LocalProviderSession(const LocalProviderSession&)            = delete;
    LocalProviderSession& operator=(const LocalProviderSession&) = delete;
    ~LocalProviderSession();

    /** 导入本次操作的资产。文件授权和曲目元数据由父进程的 Host 校验。 */
    [[nodiscard]] core::domain::Result<core::plugin::LocalMediaDescription>
    import_local(core::plugin::LocalMediaHost& host, const core::plugin::AssetRef& asset,
                 const core::domain::OperationContext& operation);

    /** 返回父进程签发的播放引用。Worker 不接触真实引用、路径或媒体流。 */
    [[nodiscard]] core::domain::Result<core::plugin::PlaybackRef>
    resolve_playback(core::plugin::LocalMediaHost& host, const core::plugin::AssetRef& asset,
                     const core::domain::OperationContext& operation);

    /** 到期或取消时请求终止和回收子进程。重复调用返回首次关停的结果。 */
    [[nodiscard]] core::domain::Result<void> shutdown(const core::domain::OperationContext& operation);

private:
    LocalProviderSession();
    struct State;
    std::unique_ptr<State> state_;
};

} /* namespace tone_ferry::platform::quickjs */
