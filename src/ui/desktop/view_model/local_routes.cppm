export module ToneFerry.UI.Desktop.LocalRoutes;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.PlaybackViewModel;

export namespace tone_ferry::ui::desktop
{
/** en: Owner-thread projection for device status and shared write gate for appearance preferences.
 * The session owns the output route and committed values.
 * zh_CN: 在拥有者线程投影设备状态并协调外观偏好写入。输出路由和已提交值由会话持有。 */
class SettingsViewModel
{
public:
    /** en: A conflict requires refreshing both settings; a failed write leaves the display unchanged.
     * zh_CN: 冲突时需刷新两项设置；写入失败时保持原显示。 */
    enum class Outcome
    {
        Saved,
        Conflict,
        Failed
    };

    /** en: Name-free status shared by device settings, accessibility and diagnostic exports.
     * zh_CN: 设备设置、无障碍反馈和导出诊断共用的状态，不含设备名。 */
    enum class OutputState
    {
        NotOpened,
        Opened,
        StartupFailed,
        Interrupted,
        Closed
    };

    /** en: Use one delivered snapshot. After a failure the bound route is historical, even if
     * the session still exposes its name. A closed output cannot be retried in this session.
     * zh_CN: 使用同一次交付的快照。故障后即使会话仍提供名称，也只代表此前的路由。
     * 已关闭的输出不能在本会话中重试。 */
    [[nodiscard]] static OutputState output_state(bool started, bool unavailable,
                                                  const core::application::OpenAudioOutput* route) noexcept
    {
        using enum OutputState;
        if (!unavailable)
            return route ? Opened : NotOpened;
        if (!started)
            return StartupFailed;
        return route ? Interrupted : Closed;
    }

    /** en: Reserve the shared write slot only for a changed, loaded scale. Pair acceptance with finish().
     * zh_CN: 仅在已加载的比例发生变化时占用共享写入槽。受理后须调用 finish()。 */
    [[nodiscard]] bool begin_font_scale(std::optional<int> committed, int requested) noexcept
    {
        return committed && *committed != requested && begin_appearance();
    }

    /** en: Reserve the slot for a changed appearance; reject overlapping writes without queuing a retry.
     * zh_CN: 为已变化的外观占用写入槽；拒绝重叠写入，不排队重试。 */
    [[nodiscard]] bool begin_appearance() noexcept
    {
        return !std::exchange(saving_, true);
    }

    /** en: Release once on synchronous rejection or completion. Only conflict refreshes a rejected revision.
     * zh_CN: 同步拒绝或异步完成时释放一次。写入被拒时仅冲突会刷新版本。 */
    [[nodiscard]] Outcome finish(const core::application::Status& result) noexcept
    {
        saving_ = false;
        if (result)
            return Outcome::Saved;
        return result.error().code_ == core::domain::ErrorCode::Conflict ? Outcome::Conflict : Outcome::Failed;
    }

private:
    bool saving_{};
};

/** en: The primary local action on Home, derived without submitting a command.
 * zh_CN: 首页本地主操作，仅从状态推导，不提交命令。 */
enum class HomeAction
{
    OpenFile,
    ContinueSaved,
    OpenQueue,
    EnableSource,
    RepairSource,
    RetryDisable,
    ViewSources,
    ViewDevices,
    ViewDiagnostics
};

/** en: One owner-thread Home projection; recent rows are present only while history is enabled.
 * zh_CN: 每个首页实例的拥有者线程投影；仅在历史记录开启时保留最近播放行。 */
struct HomeViewModel
{
    std::vector<core::domain::LocalLibraryTrack> recent_;

    /** en: Saved playback wins over a nonempty queue; provider recovery takes precedence over both. Retry disable only after a rejected disable operation.
     * zh_CN: 可恢复的播放优先于已有队列，音源恢复优先于两者。只有停用失败时才提示重试停用。 */
    [[nodiscard]] HomeAction action(core::application::PluginViewState source, const PlaybackViewState& state,
                                    bool hasRows, bool retryDisable = false) const noexcept
    {
        using enum core::application::PluginViewState;
        if (source == Disabled || source == Enabling || source == Disabling)
            return HomeAction::EnableSource;
        if (source != Enabled)
            return retryDisable ? HomeAction::RetryDisable : HomeAction::RepairSource;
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

/** en: Shared owner-thread projection for both queue views. It owns display rows, not a second playback queue.
 * zh_CN: 两处队列视图共享的拥有者线程投影；仅拥有显示行，不存储第二份播放队列。 */
template <QueueTransport Transport> class QueueViewModel
{
    using Status = core::application::Status;

public:
    /** en: Borrow the owner-thread service, which must outlive this projection.
     * zh_CN: 借用拥有者线程上的服务，服务必须比投影长寿。 */
    explicit QueueViewModel(Transport& service) noexcept : service_{service}
    {
    }

    /** en: Apply delivered controls. Refresh rows only when their committed revision changes; return whether rows changed.
     * zh_CN: 应用已交付的控制状态。仅当已提交修订号变化时重新读取行，并返回是否刷新了行。 */
    [[nodiscard]] bool apply(const platform::arch::LocalQueueControls& controls)
    {
        editable_ = controls.editable_;
        if (controls.revision_ == revision_)
            return false;
        rows_     = service_.queue();
        revision_ = controls.revision_;
        return true;
    }

    /** en: Committed row revision, absent when no persistent queue is available.
     * zh_CN: 已提交队列行的修订号；没有可用持久队列时为空。 */
    [[nodiscard]] auto revision() const noexcept
    {
        return revision_;
    }

    /** en: Read the display rows, borrowed until the next apply or destruction.
     * zh_CN: 借用显示行，直至下次 apply 或析构。 */
    [[nodiscard]] const auto& rows() const noexcept
    {
        return rows_;
    }

    /** en: Whether the most recently delivered controls permit editing.
     * zh_CN: 最近一次交付的控制状态是否允许编辑。 */
    [[nodiscard]] bool editable() const noexcept
    {
        return editable_;
    }

    /** en: Resolve a selection to a stable ID without dispatching; stale indices yield no target.
     * zh_CN: 将选中行解析为稳定标识而不提交命令，过期索引不产生目标。 */
    [[nodiscard]] std::optional<core::domain::QueueItemId> selected(int row) const noexcept
    {
        return row >= 0 && std::cmp_less(row, rows_.size()) ? std::optional{rows_[static_cast<std::size_t>(row)].id_}
                                                            : std::nullopt;
    }

    /** en: Whether the selected row is playable from the stage; editing must be available and its source not missing.
     * zh_CN: 舞台选中行能否播放：允许编辑，且来源未标记为不可用。 */
    [[nodiscard]] bool can_play_in_stage(int row) const noexcept
    {
        return editable_ && selected(row) && !rows_[static_cast<std::size_t>(row)].unavailable_;
    }

    /** en: Submit one explicit play action. No command is sent for an invalid row; otherwise preserve service errors.
     * zh_CN: 提交一次显式播放；无效行不提交命令，其余情况保留服务错误。 */
    [[nodiscard]] std::optional<Status> play_selected(int row)
    {
        if (const auto id{selected(row)})
            return service_.play_queued(*id);
        return std::nullopt;
    }

    /** en: Forward the revision captured before confirmation on the owner thread. Preserve admission errors.
     * zh_CN: 在拥有者线程转交确认前记录的修订号，保留准入错误。 */
    [[nodiscard]] Status clear(core::domain::AggregateRevision revision)
    {
        return service_.clear_queue(revision);
    }

    /** en: Submit one explicit removal. An invalid row has no admission or side effects.
     * zh_CN: 提交一次显式删除；无效行不提交、不产生副作用。 */
    [[nodiscard]] std::optional<Status> remove_selected(int row)
    {
        if (const auto id{selected(row)})
            return service_.remove_queued(*id);
        return std::nullopt;
    }

    /** en: Enqueue an explicitly selected file and its optional co-selected lyrics path; preserve service errors.
     * zh_CN: 将明确选中的文件及可选同选歌词入队，保留服务错误。 */
    [[nodiscard]] Status queue_file(std::filesystem::path path, std::string title,
                                    core::application::QueueInsertion    insertion,
                                    std::optional<std::filesystem::path> lyrics)
    {
        return service_.queue_file(std::move(path), std::move(title), insertion, std::move(lyrics));
    }

    /** en: Append a favorite, requesting playback only when play is true; no optimistic row is created.
     * zh_CN: 将收藏入队，仅在 play 为真时请求播放，不预先创建显示行。 */
    [[nodiscard]] Status use_favorite(core::domain::TrackId track, bool play)
    {
        return service_.use_favorite(track, play);
    }

    /** en: Pass an explicitly selected replacement file to the service without starting playback.
     * zh_CN: 向服务转交明确选择的替换文件，不请求启动播放。 */
    [[nodiscard]] Status reselect_favorite(core::domain::TrackId track, std::filesystem::path path,
                                           std::optional<std::filesystem::path> lyrics)
    {
        return service_.reselect_favorite(track, std::move(path), std::move(lyrics));
    }

private:
    Transport&                                     service_;
    std::optional<core::domain::AggregateRevision> revision_;
    std::vector<platform::arch::LocalQueueRowView> rows_;
    bool                                           editable_{};
};

/** en: Owner-thread local suggestions. Titles are presentation only; a selection refers to a queue
 * item or saved track, never to its title or the position occupied before a refresh.
 * zh_CN: 拥有者线程的本地搜索建议。曲名仅用于展示；选择指向队列项或已存曲目，不依赖曲名或刷新前的位置。 */
class SearchViewModel
{
    using Row     = platform::arch::LocalQueueRowView;
    using Library = core::domain::LocalLibrarySnapshot;
    using Item    = core::domain::QueueItemId;
    using Track   = core::domain::TrackId;

public:
    /** en: Queue and favorite entries can play; history alone grants no playback access.
     * zh_CN: 队列和收藏项可以请求播放，仅有历史记录不授予播放权限。 */
    enum class Source
    {
        Queue,
        Favorite,
        History
    };

    /** en: The view localizes source and one-based position. Only key_ is returned on activation.
     * zh_CN: 视图本地化来源及从 1 开始的序号；激活时仅回传 key_。 */
    struct Match
    {
        std::string               key_;
        std::string               title_;
        Source                    source_;
        std::size_t               position_;
        std::variant<Item, Track> target_;
    };

    /** en: Query the latest shared library receipt on the owner thread. Unknown until a read succeeds.
     * zh_CN: 在拥有者线程查询最新的共享曲库回执，读取成功前状态未知。 */
    [[nodiscard]] std::optional<bool> favorite(Track track) const
    {
        if (!libraryReady_)
            return std::nullopt;
        return std::ranges::contains(library_.favorites_, track, &core::domain::LocalLibraryTrack::track_);
    }

    /** en: Follow the latest library request independently of the page. Privacy writes immediately
     * invalidate cached results, even if the user leaves before completion.
     * zh_CN: 独立于页面跟踪最新资料库请求。隐私写入立即使缓存失效，即使用户在完成前切页。 */
    void begin_library(std::uint64_t ticket, bool privacyChange)
    {
        ticket_ = ticket;
        if (privacyChange)
        {
            libraryReady_ = false;
            library_      = {};
            matches_.clear();
        }
    }

    /** en: Accept only the latest receipt. Copy display data but never retain disabled history.
     * zh_CN: 只接纳最新回执，复制展示数据但不保留已停用的历史。 */
    [[nodiscard]] bool apply_library(std::uint64_t ticket, const Library& library)
    {
        if (ticket != ticket_)
            return false;
        library_.favorites_ = library.favorites_;
        libraryReady_       = true;
        if (library.recordPlayHistory_)
            library_.recentPlays_ = library.recentPlays_;
        else
            library_.recentPlays_.clear();
        matches_.clear();
        return true;
    }

    /** en: Discard previous selection keys without scanning the library when the input is cleared.
     * zh_CN: 输入清空时直接丢弃之前的选择键，不扫描资料库。 */
    void clear() noexcept
    {
        matches_.clear();
    }

    /** en: Rebuild from committed rows using the caller's Unicode-aware title predicate. The returned
     * span is borrowed until the next change. Equal titles never merge different IDs.
     * zh_CN: 按调用方提供的 Unicode 曲名匹配规则重建已提交行的建议。借用结果到下次变更，不合并同名不同标识。 */
    template <std::predicate<std::string_view> Matches>
    [[nodiscard]] std::span<const Match> filter(std::span<const Row> rows, Matches matches)
    {
        matches_.clear();
        std::size_t position{};
        for (const auto& row : rows)
        {
            ++position;
            if (!row.unavailable_ && matches(row.title_))
                matches_.push_back({"q:" + row.id_.value().to_string(), row.title_, Source::Queue, position, row.id_});
        }
        /* en: A repeated play of the same track should not shadow its playable favorite.
           zh_CN: 同一曲目的重复播放记录不应遮蔽可播放的收藏项。 */
        std::unordered_set<std::string> seen;
        const auto                      append{[&](const auto& tracks, Source source) {
            std::size_t number{};
            for (const auto& track : tracks)
            {
                ++number;
                if (!matches(track.title_))
                    continue;
                auto key{track.track_.value().to_string()};
                if (seen.insert(key).second)
                    matches_.push_back(
                        {(source == Source::Favorite ? "f:" : "h:") + key, track.title_, source, number, track.track_});
            }
        }};
        append(library_.favorites_, Source::Favorite);
        append(library_.recentPlays_, Source::History);
        return matches_;
    }

    /** en: Resolve only a currently offered key. Recheck availability against the current queue;
     * return a row, favorite ID, history-only marker, or nullopt for a stale selection.
     * zh_CN: 仅解析当前建议的键，并按最新队列复查可用性。返回行号、收藏标识或仅历史标记，失效时返回空。 */
    [[nodiscard]] std::optional<std::variant<int, Track, std::monostate>> resolve(std::string_view     key,
                                                                                  std::span<const Row> rows) const
    {
        const auto match{std::ranges::find(matches_, key, &Match::key_)};
        if (match == matches_.end())
            return std::nullopt;
        if (const auto* id{std::get_if<Item>(&match->target_)})
        {
            const auto row{std::ranges::find(rows, *id, &Row::id_)};
            if (row == rows.end() || row->unavailable_)
                return std::nullopt;
            return static_cast<int>(row - rows.begin());
        }
        if (match->source_ == Source::History)
            return std::monostate{};
        const auto track{std::get<Track>(match->target_)};
        if (std::ranges::contains(library_.favorites_, track, &core::domain::LocalLibraryTrack::track_))
            return track;
        return std::nullopt;
    }

private:
    std::uint64_t      ticket_{};
    bool               libraryReady_{};
    Library            library_;
    std::vector<Match> matches_;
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

/** en: Owner-thread admission and stale-receipt tracking shared by the Home and Favorites routes.
 * zh_CN: 首页与收藏页共享的拥有者线程准入与过期回执跟踪。 */
class LibraryRequests
{
public:
    /** en: On completion, a stale receipt may drain the request count but cannot refresh the active route.
     * zh_CN: 回执完成时，过期回执可减少在途计数，但不能刷新当前页面。 */
    struct Receipt
    {
        bool idle_{};
        bool current_{};
    };

    /** en: Allocate a ticket for one submission; call finish once even on synchronous rejection.
     * zh_CN: 为一次提交分配票据；同步拒绝时也须调用一次 finish。 */
    [[nodiscard]] std::uint64_t begin() noexcept
    {
        ++pending_;
        return ++revision_;
    }

    /** en: Invalidate the current route's tickets without discarding outstanding completions.
     * zh_CN: 使当前页面的票据过期，但保留在途回执的计数。 */
    void invalidate() noexcept
    {
        ++revision_;
    }

    /** en: Settle a previously issued ticket exactly once, on the owner thread.
     * zh_CN: 在拥有者线程结清此前发出的票据，同一票据只结清一次。 */
    [[nodiscard]] Receipt finish(std::uint64_t ticket) noexcept
    {
        return {.idle_ = --pending_ == 0, .current_ = ticket == revision_};
    }

private:
    std::uint64_t revision_{};
    std::size_t   pending_{};
};

} /* namespace tone_ferry::ui::desktop */
