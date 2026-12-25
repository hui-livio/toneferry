export module ToneFerry.Platform.Arch.LocalPlaybackSession:Api;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::platform::arch
{

/** en: Only explicitly selected files may receive durable grants; temporary bundled samples never do.
 * zh_CN: 仅明确选择的文件可持久化授权；临时解出的随包样例不会持久化。 */
enum class LocalFileLifetime : std::uint8_t
{
    UserSelection,
    TemporarySample
};

/** en: Owner-thread playback states. OutputClosed requires restarting the session before playing again.
 * zh_CN: 拥有者线程上的播放状态；OutputClosed 表示须重启会话后才能继续播放。
 */
enum class LocalPlaybackState
{
    Idle,
    Opening,
    Seeking,
    Playing,
    Pausing,
    Paused,
    Resuming,
    Stopping,
    Stopped,
    Finished,
    Failed,
    OutputClosed
};

/** en: A committed queue row for display; contains no filesystem or authorization data.
 * zh_CN: 用于显示的已提交队列项，不含文件路径或授权数据。 */
struct LocalQueueRowView
{
    core::domain::QueueItemId id_;
    std::string               title_;
    bool                      current_{};
    bool                      unavailable_{};

    bool operator==(const LocalQueueRowView&) const = default;
};

/** en: A host-issued selection key and display metadata. A key is valid only for the current submitted query.
 * zh_CN: 宿主签发的选择键与展示元数据。键仅在当前已提交查询内有效。 */
struct LocalSearchRow
{
    std::string                key_;
    std::string                title_;
    std::vector<std::string>   artists_;
    std::optional<std::string> album_;
};

/** en: One owned page. The host retains the continuation and never exposes access grants.
 * zh_CN: 一页自有结果。宿主保持续查位置，不暴露访问授权。 */
struct LocalSearchPage
{
    std::vector<LocalSearchRow> rows_;
    bool                        more_{};
};

/** en: The last committed local queue and owner-thread command availability. An error is reported once by poll().
 * zh_CN: 最近提交的本地队列与拥有者线程上的命令可用性；错误由 poll() 交付一次。 */
struct LocalQueueControls
{
    std::optional<core::domain::AggregateRevision> revision_{};
    std::optional<core::domain::QueueItemId>       playbackItem_{};
    bool                                           editable_{};
    bool                                           pending_{};
    bool                                           canNext_{};
    bool                                           canPrevious_{};
    bool                                           canPlay_{};
    bool                                           canStop_{};
    std::optional<core::domain::ServiceError>      error_{};
};

/** en: Identity of a saved item and its selected source, without a path or access grant.
 * zh_CN: 已保存队列项及所选来源的标识，不含路径或访问授权。 */
struct LocalLyricsSelection
{
    core::domain::QueueItemId item_;
    core::domain::TrackId     track_;
    core::domain::SourceId    source_;

    bool operator==(const LocalLyricsSelection&) const = default;
};

/** en: Owned lyrics for a saved queue item and its committed source. Offset belongs to the saved track.
 * zh_CN: 已保存队列项及其已提交来源的自有歌词。偏移属于已保存的曲目。 */
struct LocalLyricsDocument
{
    core::domain::QueueItemId         item_;
    core::domain::TrackId             track_;
    core::domain::SourceId            source_;
    core::application::LyricsTimeline timeline_;
    std::int32_t                      offsetMs_{};
};

/** en: Read-only playback state. On failure, error_ is the code; messageKey_, when available, distinguishes causes without exposing a path.
 * zh_CN: 只读播放状态；失败时附带错误码。若有消息键，可进一步区分原因，不暴露文件路径。
 */
struct LocalPlaybackSnapshot
{
    LocalPlaybackState                     state_{LocalPlaybackState::Idle};
    std::optional<core::domain::ErrorCode> error_{};
    std::uint32_t                          positionMs_{};
    std::uint32_t                          durationMs_{};
    std::string                            messageKey_{};
    LocalQueueControls                     queue_{};
    core::domain::PlaybackOptions          options_{};
    std::optional<LocalLyricsSelection>    lyricsSelection_{};
};

/** en: Owned owner-thread snapshot for desktop media controls. Capabilities include local transport
 * availability. The title is display text only. seekSerial_ changes on confirmed repositioning.
 * zh_CN: 供桌面媒体控制使用的拥有者线程快照，持有自己的数据。能力包含本地传输限制，
 * 标题仅供显示。seekSerial_ 在确认位置跳变时变更。 */
struct LocalMediaSnapshot
{
    core::application::PlaybackSnapshot playback_;
    std::string                         title_;
    bool                                canControl_{};
    bool                                canPause_{};
    /** en: Accepted resume intent for toggles only. Does not assert that audio has resumed.
     * zh_CN: 切换命令使用的已受理恢复意图，不表示音频已恢复。 */
    bool          resumePending_{};
    std::uint64_t seekSerial_{};
};

/** en: Owns the composition root and provider. Call all methods on the root owner thread.
 * zh_CN: 拥有组合根和音源会话；所有公开方法均在组合根拥有者线程调用。
 */
class LocalPlaybackSession
{
public:
    /** en: On the Plugin lane, return owned archive bytes or a path-free failure. Called once per Worker
     * creation, including explicit re-enable. The callback must not depend on the UI thread.
     * zh_CN: 在 Plugin 域返回自有归档字节或不含路径的错误。每次创建 Worker 时调用一次，包括显式重新启用。
     * 回调不能依赖 UI 线程。 */
    using ArchiveLoader = std::function<core::domain::Result<std::vector<std::byte>>()>;

    /** en: Independent background discovery. Do not borrow playback state. Wake waits on cancellation.
     * zh_CN: 后台独立枚举，不借用播放状态。收到取消请求时唤醒等待。 */
    using OutputDiscovery = std::function<core::audio::DeviceList(std::stop_token)>;

    /** en: Takes the trusted worker path, pinned key, output and optional loader. When supplied, the loader is
     * the only archive source. Otherwise the session owns the fixed signed archive. An empty directory disables
     * persistence; otherwise the caller must hold its instance lock until shutdown.
     * zh_CN: 接管可信 Worker 路径、固定公钥、输出与可选加载器。提供加载器时只从加载器读取归档，
     * 否则会话持有固定签名归档。目录为空时禁用持久化，否则调用者必须持有实例锁直至关停。 */
    LocalPlaybackSession(std::filesystem::path worker, std::vector<std::byte> archive,
                         std::optional<core::plugin::Ed25519PublicKey> key,
                         std::unique_ptr<core::audio::IAudioOutput> output, std::filesystem::path dataDirectory = {},
                         ArchiveLoader archiveLoader = {}, OutputDiscovery discover = {});
    /** en: Copy on owner thread. Empty if the backend cannot pin a device.
     * zh_CN: 在拥有者线程复制。后端不能固定设备时返回空回调。 */
    [[nodiscard]] OutputDiscovery output_discovery() const;
    /** en: Releases the session if explicit shutdown was omitted.
 * zh_CN: 未显式关停时兜底释放会话。
 */
    ~LocalPlaybackSession();
    LocalPlaybackSession(const LocalPlaybackSession&)            = delete;
    LocalPlaybackSession& operator=(const LocalPlaybackSession&) = delete;

    /** en: Restores provider intent and opens the selected output on Audio before accepting work.
     * Call once on the owner thread. Fixed route errors abort startup without fallback. A disabled source
     * skips loading and Worker startup until explicitly enabled. A saved current item
     * restores as Paused with a valid checkpoint position or zero, without opening media or starting the output.
     * No current item leaves playback Idle.
     * zh_CN: 由拥有者线程启动一次，恢复音源意图并在 Audio 打开所选输出后才接受工作。
     * 固定路由失败则中止启动，不回退。停用的音源须显式启用才加载包并启动 Worker。
     * 已保存的当前项恢复为 Paused，位置来自有效检查点
     * 或归零，不打开媒体或启动输出。没有当前项则保持 Idle。
     */
    [[nodiscard]] core::application::Status start(core::audio::DeviceSelection selection = {});
    /** en: Owner thread, includes failed fixed opens. A default start restores the stored preference.
     * zh_CN: 拥有者线程查询，包含固定设备打开失败。默认启动时恢复持久化选择。 */
    [[nodiscard]] bool fixed_output() const noexcept;
    /** en: Owner thread, borrowed profile directory until destruction. Empty for transient sessions.
     * zh_CN: 拥有者线程借用配置目录至析构，临时会话返回空路径。 */
    [[nodiscard]] const std::filesystem::path& preferences_path() const noexcept;
    /** en: Owner thread. True when storage is managed by the running session even after output failure.
     * zh_CN: 拥有者线程查询。运行中的会话管理存储时返回真，输出故障不改变存储归属。 */
    [[nodiscard]] bool owns_settings() const noexcept;

    /** en: Submit a read on the session database. On acceptance poll or shutdown delivers one owner-thread
     * result. An empty ID means follow system default. Rejection is synchronous and schedules no callback.
     * zh_CN: 在会话数据库提交读取。受理后由轮询或关停在拥有者线程交付一次结果。空标识表示跟随默认。
     * 同步拒绝时不调度回调。 */
    [[nodiscard]] core::application::Status
    read_output(std::move_only_function<void(core::domain::Result<std::string>) noexcept> completion);

    /** en: Owner submits the next startup route, empty pair for default. On acceptance poll delivers
     * one nonthrowing callback. Rejection is synchronous and leaves playback untouched.
     * zh_CN: 拥有者提交下次启动路由，空值对表示跟随。受理后由轮询交付一次不抛异常的回调。
     * 拒绝时同步返回，不干扰播放。 */
    [[nodiscard]] core::application::Status save_output(std::string id, std::string name,
                                                        std::function<void(core::application::Status)> completion);

    /** en: Borrow the startup output details on the owner thread; null if the session or output is closed.
     * A playback error can mean the last bound device has been lost. No I/O is performed here.
     * zh_CN: 在拥有者线程借用启动时的输出详情；会话或输出已关闭则为空。播放错误可能表示已失去原设备。
     * 此调用不执行 I/O。 */
    [[nodiscard]] const core::application::OpenAudioOutput* opened_audio_output() const noexcept;
    /** en: Owner-thread snapshot of the unique linked sink. Null for closed or unconfirmed routes.
     * zh_CN: 拥有者线程读取唯一已链接输出的快照。已关闭或未确认的路由返回空。 */
    [[nodiscard]] std::shared_ptr<const core::audio::OutputDeviceView> linked_device() const noexcept;

    /** en: Submit a read-only Database check from the owner thread. Admission includes a five-second deadline;
     * poll or shutdown delivers one non-throwing completion on the owner. Unavailable sessions reject synchronously.
     * The check never repairs or writes the database.
     * zh_CN: 从拥有者线程向 Database 域投递只读检查，截止时间为五秒。准入后由轮询或关停在拥有者线程交付
     * 一次不可抛异常的回调；会话不可用时同步拒绝。检查不修复或写入数据库。 */
    [[nodiscard]] core::application::Status
    check_local_storage(std::move_only_function<void(core::application::Status) noexcept> completion);

    /** en: On the owner thread, reads the last committed scale even if startup failed after loading it.
     * Absent until loaded or after shutdown. A readable scale does not imply edits are accepted.
     * zh_CN: 在拥有者线程读取最近提交的字体比例，即使加载后的启动步骤失败也可读取。
     * 加载前或关停后为空；可读取不表示可编辑。
     */
    [[nodiscard]] std::optional<int> font_scale() const;
    /** en: Posts one revision-checked change on the owner. Rejection is synchronous; after admission, poll or
     * shutdown delivers the non-throwing callback once on the owner. A conflict refreshes the committed snapshot without retrying.
     * zh_CN: 拥有者投递一次带版本检查的变更。拒绝同步返回；准入后由轮询或关停在拥有者线程交付一次不可抛异常的回调。
     * 发生冲突时刷新已提交快照，不自动重试。
     */
    [[nodiscard]] core::application::Status set_font_scale(int                                            percent,
                                                           std::function<void(core::application::Status)> completion);

    /** en: On the owner thread, return committed theme, motion and accessibility mode once storage has loaded. No I/O occurs here.
     * zh_CN: 在拥有者线程读取存储加载后的已提交主题、动效与无障碍模式，不执行 I/O。 */
    [[nodiscard]] std::optional<core::domain::AppearancePreferences> appearance() const;

    /** en: On the owner thread, submit one revision-checked appearance change. Same rejection and completion
     * rules as set_font_scale; both operations share the same write admission slot.
     * zh_CN: 在拥有者线程提交一次带版本检查的外观变更；准入与回调规则同 set_font_scale，两个操作共用一个写入槽。 */
    [[nodiscard]] core::application::Status set_appearance(core::domain::AppearancePreferences            preferences,
                                                           std::function<void(core::application::Status)> completion);

    /** en: Non-throwing owner-thread callback receiving a committed library view or an error.
     * Recent plays contain at most 50 distinct tracks, newest first. Hide them when recording is off.
     * zh_CN: 在拥有者线程接收已提交资料库视图或错误的回调，不得抛异常。
     * 最近播放按最新优先返回最多 50 首不同曲目。关闭记录时应隐藏这些曲目。 */
    using LibraryCompletion =
        std::move_only_function<void(core::domain::Result<core::domain::LocalLibrarySnapshot>&&) noexcept>;

    /** en: Returns the durable track matching the current selection, if any. A temporary sample has no saved ID.
     * zh_CN: 返回与当前选择相符的已保存曲目标识（若有）。临时样例没有已保存标识。 */
    [[nodiscard]] std::optional<core::domain::TrackId> saved_track() const;

    /** en: Non-throwing owner-thread callback. After admission poll or shutdown delivers one result.
     * zh_CN: 不抛异常的拥有者线程回调。准入后由轮询或关停交付一次结果。 */
    using LyricsCompletion = std::move_only_function<void(core::domain::Result<LocalLyricsDocument>&&) noexcept>;

    /** en: Load lyrics for the currently selected saved item through the signed Provider and read its track offset.
     * Does not open audio or change playback. New requests, item changes, provider disable and shutdown invalidate
     * outstanding results. An immediate error rejects admission without invoking completion.
     * zh_CN: 经已签名音源读取当前已保存队列项的歌词和曲目偏移。不打开音频或改变播放。新请求、换曲、停用音源
     * 和关停使在途结果失效；同步错误表示拒绝准入且不调用回调。 */
    [[nodiscard]] core::application::Status load_current_lyrics(LyricsCompletion completion);

    /** en: On the owner, save an absolute offset for the expected current saved selection. Reject stale selections
     * and values outside ±10 s during admission without calling completion. After admission the write targets the
     * original track even after switching. Poll or shutdown delivers the committed result once; completion must not throw.
     * zh_CN: 在拥有者线程为预期的当前已保存选件写入绝对偏移。准入时拒绝过期选件及 ±10 秒外的值，且不调用回调。
     * 准入后即使切歌也只写原曲目。轮询或关停交付一次提交结果；回调不得抛异常。 */
    [[nodiscard]] core::application::Status
    set_current_lyrics_offset(LocalLyricsSelection expected, std::int32_t offsetMs,
                              std::move_only_function<void(core::application::Status) noexcept> completion);

    /** en: Posts a database read. A rejected request returns synchronously. Otherwise poll or shutdown
     * delivers completion once on the owner thread, including cancellation.
     * zh_CN: 投递数据库读取。拒绝请求时同步返回，否则由轮询或关停在拥有者线程交付一次回调，包括取消。 */
    [[nodiscard]] core::application::Status load_local_library(LibraryCompletion completion);

    /** en: Adds or removes an already saved track without changing its queue membership. Same admission and
     * completion rules as load_local_library.
     * zh_CN: 添加或移除已保存曲目的收藏，队列成员保持原状。准入和回调规则同 load_local_library。 */
    [[nodiscard]] core::application::Status set_local_favorite(core::domain::TrackId track, bool favorite,
                                                               LibraryCompletion completion);

    /** en: Changes future history recording with an expected settings revision. Same completion rules
     * as load_local_library. A conflict requires the caller to reload before retrying.
     * zh_CN: 按预期设置修订号变更后续历史记录行为。回调规则同 load_local_library，冲突后须先重新读取。 */
    [[nodiscard]] core::application::Status set_play_history_enabled(bool enabled, std::int64_t expectedRevision,
                                                                     LibraryCompletion completion);

    /** en: Clears existing play history. Same admission and completion rules as load_local_library.
     * zh_CN: 清空已有播放历史。准入和回调规则同 load_local_library。 */
    [[nodiscard]] core::application::Status clear_play_history(LibraryCompletion completion);

    /** en: Receive one owned page or failure on the owner thread when polling after admission.
     * zh_CN: 准入后在拥有者线程轮询时接收一次自有结果页或错误。 */
    using SearchCompletion = std::move_only_function<void(core::domain::Result<LocalSearchPage>) noexcept>;

    /** en: Submit a nonempty UTF-8 query on the owner thread. Append only for the same query with more pages.
     * A new first page supersedes prior results. Synchronous rejection does not call completion.
     * zh_CN: 在拥有者线程提交非空 UTF-8 查询。仅同一查询有后页时可追加。新首页使旧结果失效，
     * 同步拒绝不回调。 */
    [[nodiscard]] core::application::Status search_local(std::string query, bool append, SearchCompletion completion);

    /** en: Cancel the current query and invalidate its keys on the owner thread. A pending receipt becomes Cancelled.
     * zh_CN: 在拥有者线程取消当前查询并使选择键失效，待交付回执返回 Cancelled。 */
    void cancel_local_search() noexcept;

    /** en: On the owner thread, admit a current result key for selection. Recheck its exact source and grant
     * before playback. Asynchronous failures are delivered by poll().
     * zh_CN: 在拥有者线程接纳当前结果键。播放前复核对应来源及授权，异步错误由 poll() 交付。 */
    [[nodiscard]] core::application::Status play_search_result(std::string_view key);

    /** en: Borrows the local provider controls for the lifetime of this owner-thread session.
     * zh_CN: 在本会话存活期间借用本地源控制接口，仅供拥有者线程调用。
     */
    [[nodiscard]] core::application::PluginApplicationService& plugins() noexcept;
    /** en: Selects an absolute file path or trusted sample. With storage enabled, only user selections are persisted,
     * after the first accepted PCM frame; poll() reports a failed transaction. The outgoing checkpoint belongs to
     * its own item. Only the latest choice starts after teardown; explicit stop teardown returns Busy. Only
     * forward a lyrics path explicitly chosen in the same selection; samples do not accept companion paths.
     * With persistence, additional user-selected paths are imported in order and committed with the first item.
     * zh_CN: 选择绝对路径的文件或可信样例。启用存储时只在首帧 PCM 被接收后持久化用户选件；事务失败通过 poll() 交付。
     * 旧检查点仅属于旧项。换曲收尾后只启动最后一次选择；显式停止收尾中返回 Busy。
     * 仅转交同次明确选择的歌词路径；样例不接受伴随文件。
     * 已启用持久化时，按顺序导入同批用户明确选择的后续路径，与首项一起提交。 */
    [[nodiscard]] core::application::Status open_file(std::filesystem::path path, std::string displayName,
                                                      LocalFileLifetime lifetime = LocalFileLifetime::UserSelection,
                                                      std::optional<std::filesystem::path> lyrics    = {},
                                                      std::vector<std::filesystem::path>   following = {});
    /** en: Authorizes and inserts a selected file without opening audio. Requires persistence. Next inserts
     * after the committed current item; Append adds at the end. After admission, poll() reports write failures.
     * Any lyrics path must come from the same explicit selection.
     * zh_CN: 授权并插入所选文件，不打开音频。要求启用持久化；Next 插在已提交当前项之后，Append 追加到队尾。
     * 准入后的写入失败由 poll() 报告。歌词路径须来自同一次明确选件。 */
    [[nodiscard]] core::application::Status queue_file(std::filesystem::path path, std::string displayName,
                                                       core::application::QueueInsertion    insertion,
                                                       std::optional<std::filesystem::path> lyrics = {});

    /** en: Copies committed display rows on the owner thread, in list order.
     * zh_CN: 在拥有者线程按列表顺序复制已提交的显示项。 */
    [[nodiscard]] std::vector<LocalQueueRowView> queue() const;

    /** en: Selects the next eligible item, preserving playback intent. The owner polls for any write failure.
     * zh_CN: 选中下一首合资格曲目，保留播放意图。拥有者通过轮询接收写入失败。 */
    [[nodiscard]] core::application::Status next();

    /** en: Restarts the current item after 3 seconds; otherwise selects the previous eligible item if there is one.
     * zh_CN: 超过 3 秒时从头播放当前曲目，否则选中上一首合资格曲目（如有）。 */
    [[nodiscard]] core::application::Status previous();

    /** en: Plays a known queue row from the beginning after a revision-checked selection and grant revalidation.
     * zh_CN: 经过修订校验和授权复验后，从头播放指定的已知队列项。 */
    [[nodiscard]] core::application::Status play_queued(core::domain::QueueItemId item);

    /** en: Removes a known queue row. A current item is replaced according to the ordered navigation rules.
     * A rejected write leaves the last committed view unchanged.
     * zh_CN: 删除指定的已知队列项。删除当前项时按顺序导航规则替换；写入被拒时保留最后已提交视图。 */
    [[nodiscard]] core::application::Status remove_queued(core::domain::QueueItemId item);

    /** en: On the owner thread, submit a clear for the confirmed revision. Poll for commit or failure.
     * A rejected transaction leaves playback untouched.
     * zh_CN: 在拥有者线程按已确认修订号提交清空，轮询获取提交结果。事务遭拒时保留播放。 */
    [[nodiscard]] core::application::Status clear_queue(core::domain::AggregateRevision revision);

    /** en: On the owner thread, posts a revision-checked options edit. Only poll publishes the committed result or error;
     * changing gain never starts output. Persistent queue required.
     * zh_CN: 在拥有者线程提交带修订检查的设置编辑；仅由轮询发布已提交结果或错误。增益变更不开启输出，须有持久队列。 */
    [[nodiscard]] core::application::Status update_options(core::domain::PlaybackOptionsPatch patch);

    /** en: On the owner thread, revalidate the favorite's source and append a new queue entry. Play selects it after commit;
     * enqueue leaves playback untouched. Failures arrive once via poll; missing files require explicit reselection.
     * zh_CN: 在拥有者线程复验收藏来源后新建队列项；播放在提交后选中新项，入队不影响现有播放。失败由轮询交付，文件缺失须显式重选。 */
    [[nodiscard]] core::application::Status use_favorite(core::domain::TrackId track, bool play);

    /** en: Explicitly authorize a replacement file for the existing favorite. Preserve its identity and every queued binding;
     * never starts audio. Errors are delivered by poll on the owner thread. Any lyrics path must be co-selected.
     * zh_CN: 明确授权替换文件并关联至现有收藏，保留收藏身份和所有已有队列绑定，不起播；拥有者线程轮询交付错误。
     * 歌词路径须来自同一次明确选件。 */
    [[nodiscard]] core::application::Status reselect_favorite(core::domain::TrackId track, std::filesystem::path path,
                                                              std::optional<std::filesystem::path> lyrics = {});

    /** en: Explicitly plays the startup item from zero, including after a failed resume. Rechecks the current public
     * local source and grant before opening media. Never uses a checkpoint; poll() reports failures after admission.
     * zh_CN: 显式从头播放启动时恢复的当前项，包括续播失败后。开流前重验当前公共本地来源和授权。
     * 不使用检查点；准入后的失败通过 poll() 交付。 */
    [[nodiscard]] core::application::Status play_restored_from_start();
    /** en: Explicitly resumes the startup item if its current local source reauthorizes and matches the saved media.
     * Requires a nonzero checkpoint. Core authorizes the offset; failures after admission are reported by poll().
     * If the same item has already reached confirmed EOF during a pause, settles it without opening media again.
     * zh_CN: 显式续播启动时恢复的当前项，要求非零检查点且当前本地来源重新验权后匹配已保存媒体。
     * 偏移由 Core 授权；准入后的失败通过 poll() 交付。同一项在暂停时已确认曲终，则仅结算曲终，不重新开流。 */
    [[nodiscard]] core::application::Status resume_restored();
    /** en: Requests retained pause while opening or playing. During opening wait for confirmed Paused. A later pause cancels pending resume.
 * zh_CN: 打开中或播放中请求保留管线的暂停。打开中须等待暂停确认。再次暂停可撤销待执行的恢复。
 */
    [[nodiscard]] core::application::Status pause();
    /** en: Seeks in milliseconds, clamped to the known duration. A released paused EOF may reopen after revalidation
     * without changing Pause intent. The owner polls for the new generation; unavailable controls return InvalidState.
     * A stale expected item is ignored.
     * zh_CN: 按毫秒定位，目标限制在已知时长内。确认曲终且管线已释放时可重验后重开，保持暂停意图。
     * 拥有者轮询新代次；不可用时返回 InvalidState。预期项已变更时忽略请求。
     */
    [[nodiscard]] core::application::Status seek(std::uint32_t                            positionMs,
                                                 std::optional<core::domain::QueueItemId> expectedItem = std::nullopt);
    /** en: On the owner thread, request a signed millisecond offset from Core's position for this item.
     * Stale items are ignored. Unavailable seeks return InvalidState; poll for completion.
     * zh_CN: 在拥有者线程按 Core 中该项的位置请求有符号毫秒偏移。忽略过期项；不可定位时返回
     * InvalidState，受理后轮询结果。 */
    [[nodiscard]] core::application::Status seek_by(std::int64_t offsetMs, core::domain::QueueItemId expectedItem);
    /** en: For playing media, an early resume waits for the matching retained pause on the same attempt.
     * zh_CN: 对已播放的媒体，提前提交的继续请求须等待同次播放中匹配的保留管线暂停回执。
     * en: Continues a confirmed pause or explicitly starts a committed idle/stopped selection. If paused at confirmed
     * EOF, advances without reopening the outgoing item. After fixed output loss, success admits an asynchronous
     * retry. Poll for Paused with AudioDeviceUnavailable if the same device cannot reopen.
     * zh_CN: 继续已确认的暂停，或显式启动空闲／停止时已提交的选曲。若暂停时已确认曲终，不重开旧项，按规则推进。
     * 固定输出中断后，成功表示受理异步重试。原设备无法重开时，轮询返回 Paused 和 AudioDeviceUnavailable。 */
    [[nodiscard]] core::application::Status resume();
    /** en: Requests cancellation without waiting. Poll for Stopped before submitting another file; OutputClosed cannot retry.
 * zh_CN: 请求取消，不等待收尾；轮询至 Stopped 后可提交下一文件，OutputClosed 则不可重试。
 */
    [[nodiscard]] core::application::Status stop();
    /** en: On the session owner, read the current media projection without draining completions,
     * acquiring a grant or opening audio. An unavailable session reports no usable controls.
     * zh_CN: 会话拥有者读取当前媒体投影，不消费回执、不申请授权、不开启音频。
     * 会话不可用时不提供控制能力。 */
    [[nodiscard]] LocalMediaSnapshot media_snapshot() const;

    /** en: Delivers ready results. Playing means the output accepted PCM and any required insertion committed.
     * After shutdown, polling returns OutputClosed.
     * zh_CN: 交付就绪结果。Playing 表示输出已接收 PCM，且所需的入队事务已提交。关停后轮询返回 OutputClosed。 */
    [[nodiscard]] LocalPlaybackSnapshot poll();
    /** en: Stops admission, cancels and drains work, then releases the provider and output.
 * zh_CN: 停止接收新工作，取消并收回在途任务，再释放音源和输出。
 */
    [[nodiscard]] core::application::Status shutdown();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
    OutputDiscovery       discover_;
};

} /* namespace tone_ferry::platform::arch */
