export module ToneFerry.Platform.Arch.InstanceBus;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::platform::arch
{
/**
 * en: User-session command transport only. The data-directory lock remains the sole authority to open storage.
 * zh_CN: 只传送用户会话命令。只有数据目录锁能授予打开存储的权限。
 */
class InstanceBus
{
public:
    /** en: Desktop identity used for both service and object names.
     * zh_CN: 同时用于派生服务名和对象路径的桌面身份。 */
    static constexpr std::string_view kApplicationId{TONE_FERRY_APPLICATION_ID};
    /** en: Inclusive limits on the raw batch before URI normalization or deduplication.
     * zh_CN: URI 规范化和去重之前的原始批次上限（含端点）。 */
    static constexpr std::size_t kMaxFiles{128};
    static constexpr std::size_t kMaxUriBytes{16 * 1024};
    static constexpr std::size_t kMaxBatchBytes{256 * 1024};

    /**
     * en: On the Qt application thread while holding the lock, publish the existing absolute data directory's
     * digest. Registration failures disable forwarding only. The stored handler receives an owned UTF-8 URI
     * batch or an empty vector for activation, on that thread. It must validate local URIs before enqueueing,
     * return promptly and never destroy this listener from the callback.
     * zh_CN: 在 Qt 应用线程持锁时发布已存在的数据目录绝对路径摘要。注册失败仅停用转发。
     * 保存的处理函数在该线程接管 UTF-8 URI 批次，空向量表示激活。须在入队前验证本地 URI，
     * 及时返回，不能在回调内销毁监听器。
     */
    [[nodiscard]] static core::domain::Result<std::unique_ptr<InstanceBus>>
    listen(const std::filesystem::path&                                        dataDirectory,
           std::function<core::domain::Result<void>(std::vector<std::string>)> handler);

    /**
     * en: Only after lock contention in a secondary Qt process, submit once to a matching absolute directory.
     * Empty input activates. Nonempty entries are UTF-8 URIs within the limits above. Synchronously waits up
     * to two seconds for discovery and replies. A lost acknowledgement has unknown outcome; never resubmit.
     * zh_CN: 仅在第二个 Qt 进程遇到锁冲突时，向匹配的绝对目录提交一次。空批次表示激活。
     * 每项须为上述限额内非空 UTF-8 URI。同步等待服务发现和应答合计至多两秒。回执丢失时结果未知，不能重发。
     */
    [[nodiscard]] static core::domain::Result<void> forward(const std::filesystem::path&    dataDirectory,
                                                            const std::vector<std::string>& uris);

    /** en: On the application thread, reject further commands with Busy before tearing down the handler's targets.
     * zh_CN: 在应用线程销毁回调依赖前调用，此后收到的命令一律返回 Busy。 */
    void stop_accepting() noexcept;

    /** en: Release registration on the application thread before releasing the data-directory lock.
     * zh_CN: 在应用线程先释放注册再释放数据目录锁。 */
    ~InstanceBus();
    InstanceBus(const InstanceBus&)            = delete;
    InstanceBus& operator=(const InstanceBus&) = delete;

private:
    struct Listener;
    explicit InstanceBus(std::unique_ptr<Listener> listener);
    std::unique_ptr<Listener> listener_;
};
} /* namespace tone_ferry::platform::arch */
