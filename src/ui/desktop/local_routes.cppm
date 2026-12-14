export module ToneFerry.UI.Desktop.LocalRoutes;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.PlaybackViewModel;

export namespace tone_ferry::ui::desktop
{
/** en: The primary local action on Home, derived without submitting a command.
 * zh_CN: 首页本地主操作，仅从状态推导，不提交命令。 */
enum class HomeAction
{
    OpenFile,
    ContinueSaved,
    OpenQueue,
    EnableSource,
    RepairSource
};

/** en: One owner-thread Home projection; recent rows are present only while history is enabled.
 * zh_CN: 每个首页实例的拥有者线程投影；仅在历史记录开启时保留最近播放行。 */
struct HomeViewModel
{
    std::vector<core::domain::LocalLibraryTrack> recent_;

    /** en: Saved playback wins over a nonempty queue; a disabled/unavailable provider takes precedence over either.
     * zh_CN: 可恢复的播放优先于已有队列，停用或不可用的音源优先于两者。 */
    [[nodiscard]] HomeAction action(core::application::PluginViewState source, const PlaybackViewState& state,
                                    bool hasRows) const noexcept
    {
        using enum core::application::PluginViewState;
        if (source == Disabled || source == Enabling || source == Disabling)
            return HomeAction::EnableSource;
        if (source != Enabled)
            return HomeAction::RepairSource;
        if (state.primary_ == PlaybackAction::PlayFromStart)
            return HomeAction::ContinueSaved;
        if (hasRows && !state.snapshot_.queue_.playbackItem_)
            return HomeAction::OpenQueue;
        return HomeAction::OpenFile;
    }

    /** en: Replace visible titles with the delivered snapshot, discarding private history when recording is off.
     * zh_CN: 以交付的快照替换标题，关闭记录时丢弃私有历史。 */
    void apply(core::domain::LocalLibrarySnapshot snapshot)
    {
        recent_ = snapshot.recordPlayHistory_ ? std::move(snapshot.recentPlays_)
                                              : std::vector<core::domain::LocalLibraryTrack>{};
    }
};

/** en: Queue-page projection. It owns display rows, never a playback cursor or a second domain queue.
 * zh_CN: 队列页投影，仅拥有显示行，不保存播放游标或第二份领域队列。 */
struct QueueViewModel
{
    std::optional<core::domain::AggregateRevision> revision_;
    std::vector<platform::arch::LocalQueueRowView> rows_;
    bool                                           editable_{};

    /** en: Resolve the selected view row to a stable ID; stale indices yield no command target.
     * zh_CN: 将显示行转换为稳定标识，过期索引不产生操作目标。 */
    [[nodiscard]] std::optional<core::domain::QueueItemId> selected(int row) const noexcept
    {
        return row >= 0 && std::cmp_less(row, rows_.size()) ? std::optional{rows_[static_cast<std::size_t>(row)].id_}
                                                            : std::nullopt;
    }
};

/** en: Favorites-page snapshot. Selection is local; inspecting a row cannot affect playback.
 * zh_CN: 收藏页快照，选中行属于页面本地状态，读取条目不影响播放。 */
struct FavoritesViewModel
{
    std::optional<core::domain::LocalLibrarySnapshot> snapshot_;

    /** en: Return the selected saved track, not a queue entry, filesystem path or access grant.
     * zh_CN: 返回所选收藏曲目标识，而非队列项、文件路径或访问授权。 */
    [[nodiscard]] std::optional<core::domain::TrackId> selected(int row) const noexcept
    {
        if (!snapshot_ || row < 0 || !std::cmp_less(row, snapshot_->favorites_.size()))
            return std::nullopt;
        return snapshot_->favorites_[static_cast<std::size_t>(row)].track_;
    }
};
} /* namespace tone_ferry::ui::desktop */
