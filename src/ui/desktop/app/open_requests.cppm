export module ToneFerry.UI.Desktop.OpenRequests;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

export namespace tone_ferry::ui::desktop
{
/** en: Owns ordered file batches until the UI thread can start another selection.
 * zh_CN: 在 UI 线程可开始下一次选曲之前，按接收顺序保存各批文件。 */
class OpenRequests
{
public:
    /** en: Accept a validated local batch or activation (empty) on the UI thread. Reject overflow,
     * shutdown and unavailable playback without retaining any paths from the rejected command.
     * zh_CN: UI 线程接收已校验的本地批次或激活命令（空）。积压超限、关停或无法播放时拒绝，
     * 不保留被拒命令的路径。 */
    [[nodiscard]] core::domain::Result<void> accept(std::vector<std::filesystem::path>           files,
                                                    const platform::arch::LocalPlaybackSnapshot& state, bool closing,
                                                    bool enabled)
    {
        using namespace core::domain;
        constexpr std::size_t kMaxBatches{16};
        if (closing || (!files.empty() && pending_.size() >= kMaxBatches))
            return std::unexpected(
                ServiceError{.code_ = ErrorCode::Busy, .messageKey_ = "desktop.busy", .safeDetails_ = {}});
        if (files.empty())
            return {};
        if (!enabled || !state.queue_.revision_ || state.state_ == platform::arch::LocalPlaybackState::OutputClosed)
            return std::unexpected(ServiceError{
                .code_ = ErrorCode::InvalidState, .messageKey_ = "desktop.unavailable", .safeDetails_ = {}});
        pending_.push_back(std::move(files));
        return {};
    }

    /** en: On the owner thread take at most one batch after polling. A new Load must not cancel
     * the previous first-frame transaction. Empty means the pump has no work to start this tick.
     * zh_CN: 拥有者轮询后至多取一批，避免新加载取消上一批首帧事务。空表示本次无需开始新工作。 */
    [[nodiscard]] std::vector<std::filesystem::path> take(const platform::arch::LocalPlaybackSnapshot& state,
                                                          bool                                         enabled)
    {
        using enum platform::arch::LocalPlaybackState;
        if (!enabled || state.state_ == OutputClosed)
            clear();
        if (pending_.empty() || !state.queue_.editable_ || state.state_ == Stopping)
            return {};
        auto files{std::move(pending_.front())};
        pending_.pop_front();
        return files;
    }

    /** en: The owner must keep polling while a batch is waiting.
     * zh_CN: 存在等待批次时，拥有者须继续轮询。 */
    [[nodiscard]] bool waiting() const noexcept
    {
        return !pending_.empty();
    }

    /** en: Discard unstarted requests on explicit stop, source disable or shutdown.
     * zh_CN: 显式停止、停用音源或关停时丢弃尚未启动的请求。 */
    void clear() noexcept
    {
        pending_.clear();
    }

private:
    std::deque<std::vector<std::filesystem::path>> pending_;
};
} /* namespace tone_ferry::ui::desktop */
