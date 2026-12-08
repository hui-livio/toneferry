export module ToneFerry.Core.Application:PluginApplicationService;

import ToneFerry.Core.Domain;

export namespace tone_ferry::core::application
{
/** en: Only Enabled admits playback. Disabled means that both the worker and its active grants have been released.
 * zh_CN: 仅 Enabled 接受播放请求；Disabled 表示 Worker 和在用授权均已释放。
 */
enum class PluginViewState
{
    Unavailable,
    Enabled,
    Disabling,
    Disabled,
    Enabling
};

/** en: Owner-thread controls for the signed local provider in this session; no worker handles cross this boundary.
 * zh_CN: 在拥有者线程管理本会话签名本地源，不向调用方暴露 Worker 句柄。
 */
class PluginApplicationService
{
public:
    /** en: Read the last delivered lifecycle state, without waiting for work.
     * zh_CN: 读取已交付的生命周期状态，不等待后台工作。
     */
    [[nodiscard]] virtual PluginViewState local_source_state() const noexcept = 0;
    /** en: Submit a state change; poll the owning session for completion. Transitions reject overlapping commands.
     * A failed enable remains unavailable and can be retried after repair; enabling never resumes a track.
     * zh_CN: 提交切换请求后轮询拥有会话以交付结果；切换中拒绝重叠命令。启用失败保持不可用，修复后可重试；启用不续播。
     */
    [[nodiscard]] virtual domain::Result<void> set_local_source_enabled(bool enabled) = 0;

protected:
    ~PluginApplicationService() = default;
};
} /* namespace tone_ferry::core::application */
