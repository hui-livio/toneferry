export module ToneFerry.UI.Desktop.OutputPreferences;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

export namespace tone_ferry::ui::desktop
{
/** en: Single owner-thread request at a time. Background discovery owns its adapter and never touches playback.
 * zh_CN: 拥有者线程每次发起一个请求。后台枚举独占适配器，不访问播放中的输出。 */
class OutputPreferences
{
    struct Snapshot
    {
        core::audio::DeviceList devices_;
        std::string             id_;
        std::int64_t            revision_{};
        bool                    failed_{};
        bool                    resetRequired_{};
    };

public:
    /** en: Borrow the session until destruction. zh_CN: 借用会话到析构。 */
    explicit OutputPreferences(platform::arch::LocalPlaybackSession& session) : session_{session}
    {
    }

    /** en: Refresh while idle. Empty profiles cannot persist a selection.
     * zh_CN: 空闲时刷新。没有配置目录时无法持久化选择。 */
    void refresh();

    /** en: Submit a listed ID or empty for system default. Only a committed change affects the next start.
     * zh_CN: 提交列表中的标识或用空值跟随系统。仅提交成功才影响下次启动。 */
    void save(std::string id);

    /** en: Consume a result once without waiting. Failure retains the previous choice.
     * zh_CN: 非阻塞地消费一次结果。失败时保留原选择。 */
    bool poll();

    /** en: True until poll consumes the request. zh_CN: 轮询消费请求前为真。 */
    bool busy() const
    {
        return pending_.valid() || rejected_;
    }

    /** en: Last result failed. zh_CN: 最近一次操作是否失败。 */
    bool failed() const
    {
        return current_.failed_;
    }

    /** en: A malformed route permits only an explicit reset to system default.
     * zh_CN: 路由损坏时仅允许显式重置为跟随系统默认。 */
    bool reset_required() const
    {
        return current_.resetRequired_;
    }

    /** en: Borrow until the next result. Empty means default only for a valid route.
     * zh_CN: 借用至下一次结果。仅当路由有效时，空值表示跟随默认。 */
    const std::string& selected_id() const
    {
        return current_.id_;
    }

    /** en: Borrow until next result. zh_CN: 借用至下一次结果。 */
    const core::audio::DeviceList& devices() const
    {
        return current_.devices_;
    }

private:
    platform::arch::LocalPlaybackSession&   session_;
    Snapshot                                current_;
    std::future<Snapshot>                   pending_;
    std::future<std::optional<std::string>> route_;
    bool                                    rejected_{};
    /* en: Destroy first to request cancellation and join before releasing the result.
     * zh_CN: 最先析构，先请求取消并等待线程退出，再释放结果。 */
    std::jthread discovery_;
};
} /* namespace tone_ferry::ui::desktop */
