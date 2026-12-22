export module ToneFerry.Platform.QuickJS;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::platform::quickjs
{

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
struct ProviderLogEvent
{
    std::string_view          event_;
    std::string_view          pluginId_;
    std::string_view          providerId_;
    std::string_view          version_;
    core::domain::OperationId operation_;
};

/** Runs inline on Plugin. Consume borrowed strings during the callback and do not reenter the session. */
using ProviderLogSink = std::move_only_function<void(const ProviderLogEvent&) noexcept>;

/**
 * en: Parent-owned authority from the verified load plan, never supplied by the worker.
 * zh_CN: 父进程从已验签加载计划取得的授权，不接受 Worker 指定。
 */
struct StorageScope
{
    core::domain::PluginId plugin_;
    std::string            version_;
    std::uint64_t          quotaBytes_{};
    std::uint32_t          maxKeys_{};
};

/** en: On Plugin, read one key from this signed scope before the deadline. Missing values are nullopt;
 * present values are owned UTF-8 JSON bytes. Borrowed arguments expire when the callback returns.
 * zh_CN: 在 Plugin 域按签名授权及截止时间读取一键；缺键返回 nullopt，有值返回自有 UTF-8 JSON 字节。借用参数仅本次回调有效。 */
using StorageHost = std::function<core::domain::Result<std::optional<std::vector<std::byte>>>(
    const StorageScope&, std::string_view, const core::domain::OperationContext&)>;

/** en: One ordered change: nullopt removes the key; otherwise the owned bytes contain one UTF-8 JSON value.
 * zh_CN: 单个有序变更；nullopt 删除键，否则自有字节包含一个 UTF-8 JSON 值。 */
struct StorageWrite
{
    std::string                           key_;
    std::optional<std::vector<std::byte>> value_;
};

/** en: On Plugin, apply the entire owned batch atomically under the signed scope and deadline. Borrowed arguments
 * expire on return. Enforce final occupancy in the transaction; return OutcomeUnknown for an unconfirmed commit.
 * zh_CN: 在 Plugin 域按签名范围和截止时间原子应用自有批次；借用参数在返回时失效。
 * 事务内检查最终占用；无法确认提交时返回 OutcomeUnknown。 */
using StorageWriter = std::function<core::domain::Result<void>(const StorageScope&, std::vector<StorageWrite>,
                                                               const core::domain::OperationContext&)>;

/**
 * @brief 持有已验签且完成初始化的本地 Provider 进程。
 * start 使用宿主配置的 Worker 绝对路径和官方公钥。调用方在同一 Plugin 执行域串行调用。
 * 显式关停会在原实例上运行可选的 dispose。析构仅触发进程清理兜底。
 */
class LocalProviderSession
{
public:
    /** en: The session owns its callbacks. Storage requires a signed grant and reader; writes also require a writer.
     * zh_CN: 会话持有回调；存储需要签名授权和读取回调，写入还需写入回调。 */
    [[nodiscard]] static core::domain::Result<std::unique_ptr<LocalProviderSession>>
    start(const std::filesystem::path& trustedWorker, std::span<const std::byte> archive,
          const std::optional<core::plugin::Ed25519PublicKey>& officialKey,
          const core::domain::OperationContext& operation, ProviderLogSink logger = {}, StorageHost storage = {},
          StorageWriter writer = {});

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

    /** en: In the serialized Plugin domain, dispatch signed local getLyrics. The trusted loader is called at
     * most once with the effective operation deadline; bind it to an authorized asset before calling. The
     * Worker only sees a per-call receipt or a structured error, never lyrics text or a path. Missing capability
     * returns Unsupported without running the loader. Loader exceptions propagate and close the session.
     * zh_CN: 在串行 Plugin 域分派已验签的本地 getLyrics。可信读取器最多调用一次，收到实际截止时间；调用前须绑定
     * 已授权资产。Worker 只接收本次回执或结构化错误，不接触歌词正文或路径。未声明能力时返回 Unsupported，
     * 不运行读取器；读取器抛出的异常向上传递并关闭会话。 */
    [[nodiscard]] core::domain::Result<void>
    get_lyrics(const core::domain::OperationContext&                                                   operation,
               const std::function<core::domain::Result<void>(const core::domain::OperationContext&)>& loader);

    /** en: On the serialized Plugin domain, dispatch search for a host-bound query page. Borrow the loader
     * for at most one synchronous call with the effective deadline. Publish its page only after success.
     * Legacy packages return Unsupported without invoking it. Exceptions close the channel and propagate.
     * zh_CN: 在串行 Plugin 域为宿主绑定的一页查询分派搜索。同步借用读取器，按实际截止时间最多调用一次。
     * 仅在成功后发布该页。旧包返回 Unsupported 且不调用读取器。异常会关闭通道并向上传递。 */
    [[nodiscard]] core::domain::Result<void>
    search(const core::domain::OperationContext&                                                   operation,
           const std::function<core::domain::Result<void>(const core::domain::OperationContext&)>& loader);

    /** en: On Plugin, report whether the local channel is still open after a call. This does not probe the
     * Worker or promise that another call will succeed.
     * zh_CN: 在 Plugin 域查询调用结束后本地通道是否仍打开。不探测 Worker，也不保证下次调用成功。 */
    [[nodiscard]] bool channel_open() const noexcept;

    /** 到期或取消时请求终止和回收子进程。重复调用返回首次关停的结果。 */
    [[nodiscard]] core::domain::Result<void> shutdown(const core::domain::OperationContext& operation);

private:
    LocalProviderSession();
    struct State;
    std::unique_ptr<State> state_;
};

} /* namespace tone_ferry::platform::quickjs */
