export module ToneFerry.Core.Data:Api;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::data
{

/**
 * en: A consistent appearance snapshot and the maximum revision across all settings (zero for an empty table).
 * zh_CN: 一致的外观快照及所有设置的最大修订号（空表为零）。
 */
struct FontScaleSnapshot
{
    int                           percent_{100};
    std::int64_t                  revision_{};
    domain::AppearancePreferences appearance_{};
};

/** en: Host-owned lifecycle intent and the original public key. This snapshot never authenticates a package.
 * zh_CN: 宿主管理的启停意图和最初绑定的公钥。此快照本身不认证任何包。 */
struct PluginActivation
{
    std::array<unsigned char, 32> pinnedKey_{};
    bool                          enabled_{};

    /** en: Compare both the key pin and the committed intent.
     * zh_CN: 同时比较绑定公钥与已提交的意图。 */
    bool operator==(const PluginActivation&) const = default;
};

/** en: Owned identity of an immutable, host-verified package. Never accept these fields from JS.
 * zh_CN: 宿主已验签的不可变包的自有标识，禁止从 JS 接收这些字段。 */
struct PluginVersion
{
    std::string version_;
    std::string packageDigest_;
    std::string signerKeyId_;
    std::string signerFingerprint_;
    std::string manifestJson_;

    /** en: Compare all installation metadata. zh_CN: 比较全部安装元数据。 */
    bool operator==(const PluginVersion&) const = default;
};

/** en: FirstInstall requires an absent binding. Existing requires the previously pinned signer.
 * zh_CN: FirstInstall 要求尚未绑定公钥，Existing 要求签名者符合既有绑定。 */
enum class PluginBinding
{
    Existing,
    FirstInstall
};

/** en: Owned installation snapshot. Empty slots grant no access. Reverify bytes before loading.
 * zh_CN: 自有安装快照，空槽不授予访问权，加载前必须重新验证包字节。 */
struct PluginSlots
{
    std::optional<PluginVersion> active_;
    std::optional<PluginVersion> previous_;

    /** en: Compare both slots for stale writes. zh_CN: 比较双槽以识别过期写入。 */
    bool operator==(const PluginSlots&) const = default;
};

/**
 * en: Supplied only by the trusted Host from the verified package and its signed storage permission, never by JS.
 * The repository additionally checks the current enabled installation and trusted active version on each call.
 * zh_CN: 仅由可信 Host 从已验签包和签名存储权限构造，不接受 JS 指定。仓储每次还核对安装、启用和受信活动版本。
 */
struct PluginStorageScope
{
    domain::PluginId plugin_;
    std::string      version_;
    std::uint64_t    quotaBytes_{};
    std::uint32_t    maxKeys_{};
};

/**
 * en: An owned byte value (including an empty one) means set; nullopt means idempotent removal. The Host must
 * reject secret-bearing types before serialization; opaque bytes do not retain JS type or credential provenance.
 * zh_CN: 自有字节值（含空值）表示写入，nullopt 表示幂等删除。Host 须在序列化前拒绝敏感类型，
 * 不透明字节不保留 JS 类型或凭证来源信息。
 */
struct PluginStorageChange
{
    std::string                           key_;
    std::optional<std::vector<std::byte>> value_;
};

/** en: Choose the newest 50 playback events or the newest 50 distinct track IDs for a library snapshot.
 * Both views keep the last inserted event first when timestamps tie. Neither changes stored history.
 * zh_CN: 资料库快照可取最近 50 次播放或最近 50 首不同曲目。时间相同时均以后插入的事件优先，不改变存储的历史。 */
enum class RecentPlayView
{
    Events,
    DistinctTracks
};

/** en: Owned metadata for one active public source. Its stable ID identifies an asset but grants no access.
 * zh_CN: 一个活动公共来源的自有元数据。稳定标识仅定位资产，不授予访问权限。 */
struct LocalSearchItem
{
    domain::LocalAssetId       stableId_;
    std::string                title_;
    std::vector<std::string>   artists_;
    std::optional<std::string> album_;
};

/** en: Sources in ascending ID order. Only the Host keeps the exclusive next-page boundary, absent on the last page.
 * zh_CN: 按标识升序排列的来源。仅宿主保留下页的排他起点，末页不带起点。 */
struct LocalSearchPage
{
    std::vector<LocalSearchItem>        items_;
    std::optional<domain::LocalAssetId> next_;
};

/** en: An item's stored public source selection. A routing hint only; never an authorization or a checkpoint.
 * zh_CN: 队列项保存的公共来源选择。仅作路由提示，不是授权，也不是检查点。 */
struct LocalQueueSelection
{
    domain::SourceId   source_;
    domain::ProviderId provider_;
    std::string        stableId_;

    bool operator==(const LocalQueueSelection&) const = default;
};

/** en: Host-owned UTF-8 tags for one import. Empty title falls back to the authorized display name.
 * zh_CN: 宿主持有的单条导入 UTF-8 标签。标题为空时回退到已授权显示名。 */
struct LocalTrackMetadata
{
    std::string              title_{};
    std::vector<std::string> artists_{};
    std::string              album_{};
};

/** en: One local queue entry; multiple entries may reference the same saved track.
 * zh_CN: 一个本地队列项；多个队列项可引用同一已保存曲目。 */
struct LocalQueueItem
{
    domain::QueueItemId                id_;
    domain::TrackId                    track_;
    std::optional<LocalQueueSelection> selection_ = std::nullopt;
    bool                               unavailable_{};
    std::string                        title_{};
    std::optional<std::int64_t>        shuffleRank_{};

    /** en: Compares stable entry identity, not its display metadata or routing hints.
     * zh_CN: 仅比较稳定的队列项身份，不比较显示元数据或路由提示。 */
    bool operator==(const LocalQueueItem& other) const noexcept
    {
        return id_ == other.id_ && track_ == other.track_;
    }
};

/** en: A validated position for the snapshot's current item. Still only a hint until the Host revalidates the
 * source and exact edition for a new playback attempt; it grants no access to media.
 * zh_CN: 已校验且属于快照当前项的位置。在宿主为新一次播放重验来源和确切版本前仅作提示，不授予媒体访问权限。 */
struct LocalQueueCheckpoint
{
    domain::SourceId     source_;
    domain::MediaEdition edition_;
    std::uint32_t        positionMs_{};
};

/** en: Owned fixed-queue snapshot. Vector order is the stored list order; revision zero denotes the initial empty queue.
 * zh_CN: 固定队列的自有快照。向量顺序为已保存的列表顺序；初始空队列的修订号为零。 */
struct LocalQueueSnapshot
{
    domain::AggregateRevision           revision_{};
    std::vector<LocalQueueItem>         items_;
    std::optional<domain::QueueItemId>  current_;
    std::optional<LocalQueueCheckpoint> checkpoint_;
    std::optional<LocalQueueSelection>  selection_;
    domain::PlaybackOptions             options_{};
};

/** en: Identity of a co-selected sibling .lrc; stored only as part of its audio asset's authorization.
 * zh_CN: 同选的相邻 .lrc 文件的身份，仅作为对应音频资产授权的一部分保存。 */
struct LocalLyricsIdentity
{
    std::uint64_t device_{};
    std::uint64_t inode_{};
    std::uint64_t size_{};
    std::int64_t  modifiedNs_{};

    bool operator==(const LocalLyricsIdentity&) const = default;
};

/** en: Host-only selection and Linux file identity. A saved path is a hint, not proof of authorization.
 * zh_CN: 仅供宿主使用的选件和 Linux 文件身份。保存的路径只是提示，不能证明当前授权。 */
struct LocalAssetSelection
{
    std::filesystem::path              path_;
    std::string                        displayName_;
    std::string                        deviceId_;
    std::string                        inode_;
    std::uint64_t                      size_{};
    std::int64_t                       modifiedNs_{};
    std::optional<LocalLyricsIdentity> lyrics_{};
};

/** en: Persisted, owner-scoped authorization transitions; revocation is irreversible for an asset ID.
 * zh_CN: 仅持有者可执行的授权状态迁移；同一资产 ID 的撤销不可逆。 */
enum class LocalAssetChange
{
    Activate,
    DiscardStaged,
    Revoke,
    FinishRevocation
};

/** en: Placement and activation policy for a newly authorized local queue entry.
 * zh_CN: 新授权本地队列项的插入位置及是否立即设为当前项。
 */
enum class LocalQueueInsertMode
{
    PlayNow,
    Next,
    Append,
    PlayFavorite,
    AppendFavorite
};

/**
 * en: Owns one SQLite connection. Construct, use and destroy it on the serial Database execution domain.
 * zh_CN: 独占一个 SQLite 连接。须在串行 Database 执行域内创建、使用和销毁。
 */
class DatabaseService
{
public:
    /**
     * en: Opens toneferry.db in the absolute ToneFerry data directory resolved by the caller. The caller
     * holds the application instance lock and supplies trusted parent directories. Missing paths are created.
     * Existing objects must have private permissions. An otherwise valid local queue's dangling current reference
     * and its checkpoint are cleared together at startup. Other integrity errors leave stored rows in place and
     * return a structured error. The returned pointer exclusively owns the service.
     * zh_CN: 在调用方解析的 ToneFerry 绝对数据目录中打开 toneferry.db。调用方持有应用实例锁，并提供可信父目录。
     * 缺失的路径会创建，已有对象须具有私有权限。启动时一并清除其余结构有效的本地队列的悬空当前项引用和检查点。
     * 其他完整性错误返回结构化错误并保留已存数据。返回指针独占服务。
     */
    [[nodiscard]] static domain::Result<std::unique_ptr<DatabaseService>>
    open(const std::filesystem::path& dataDirectory);

    /**
     * en: Checks consistency and foreign keys. Returns an error on corruption or an unreadable database.
     * zh_CN: 检查数据库一致性与外键。数据库损坏或不可读时返回错误。
     */
    [[nodiscard]] domain::Result<void> health() const;

    /** en: Runs a read-only check on the owning Database lane. Observes request expiry and cancellation and the
     * worker stop token during SQLite scans and lock waits. Returns Cancelled or DeadlineExceeded on interruption.
     * zh_CN: 在拥有连接的 Database 域执行只读检查；SQLite 扫描和锁等待期间观察请求到期、取消及工作线程的停止令牌。
     * 中断时返回 Cancelled 或 DeadlineExceeded。 */
    [[nodiscard]] domain::Result<void> health(const domain::OperationContext& context, std::stop_token stop) const;

    /**
     * en: Creates an independent, integrity-checked SQLite Online Backup in the private backups directory.
     * The caller holds the application instance lock and runs this on the Database domain. Existing backups
     * are never replaced; no retention policy is applied.
     * zh_CN: 在私有备份目录中创建经完整性检查的独立 SQLite Online Backup。调用方持有应用实例锁，
     * 并在 Database 执行域调用。既有备份不会被覆盖；当前不执行保留数量清理。
     */
    [[nodiscard]] domain::Result<std::filesystem::path> create_backup();

    /**
     * en: Validates a private backup and atomically publishes a recovered database at a new path without
     * opening, replacing or deleting the active database. The parent must already be private and owned by
     * the current user; an existing destination is rejected. The caller holds the application instance lock.
     * zh_CN: 校验私有备份后，将恢复出的数据库原子发布到新路径；不会打开、替换或删除活动数据库。
     * 目标父目录须已存在、归当前用户所有且权限为 0700；目标已存在时拒绝恢复。调用方持有应用实例锁。
     */
    [[nodiscard]] static domain::Result<void> restore_backup(const std::filesystem::path& backup,
                                                             const std::filesystem::path& destination);

    /** en: With the application instance lock held, remove local LRC associations atomically before
     * downgrading to a build that only understands empty media identity JSON. Leaves audio grants, queue,
     * and per-track offsets intact. Safe to repeat; back up first to retain associations for a future upgrade.
     * zh_CN: 持有应用实例锁时，在降级到只识别空媒体身份 JSON 的构建之前原子移除本地 LRC 关联。
     * 保留音频授权、队列和曲目偏移。可重复执行；如需日后升级时保留关联，先备份。 */
    [[nodiscard]] domain::Result<void> prepare_lyrics_rollback();

    /**
     * en: On the Database domain, copy committed WAL frames to the main file without waiting on readers.
     * A pinned reader or competing checkpointer returns Busy; an exhausted shutdown budget returns DeadlineExceeded.
     * zh_CN: 在 Database 域将已提交 WAL 帧写回主库，不等待读者。旧快照或并发检查点返回 Busy，关停预算用尽返回 DeadlineExceeded。
     */
    [[nodiscard]] domain::Result<void> checkpoint(domain::SteadyTimePoint deadline);

    /**
     * en: Reads one consistent snapshot on the Database domain; a missing key means 100%, not a write.
     * Malformed stored data or a failed read returns an error instead of a default snapshot.
     * zh_CN: 在 Database 执行域读取一致快照；缺键取 100%，不写回。数据格式错误或读取失败时返回错误而非默认快照。
     */
    [[nodiscard]] domain::Result<FontScaleSnapshot> load_font_scale() const;

    /** en: On Database, return the fixed device ID or an empty string for a missing or follow-default setting.
     * Corrupt routes fail closed so an invalid selection cannot redirect sound.
     * zh_CN: 在 Database 域返回固定设备 ID，缺键或跟随默认时返回空串。损坏的路由返回错误，避免误转输出。 */
    [[nodiscard]] domain::Result<std::string> load_output_device() const;

    /** en: On Database, save the fixed ID and display name or reset with two empty strings, even after corruption.
     * Inputs are borrowed for this call. A stale revision returns Conflict without changing settings.
     * zh_CN: 在 Database 域保存固定 ID 与显示名称，或用两个空串显式重置损坏的设置。
     * 输入仅在调用期间借用，修订过期返回 Conflict 且不改变设置。 */
    [[nodiscard]] domain::Result<FontScaleSnapshot> set_output_device(std::string_view id, std::string_view name,
                                                                      std::int64_t expectedRevision);

    /**
     * en: On the Database domain, atomically stores 100..200 in steps of 25 and returns the committed snapshot.
     * Invalid input returns InvalidArgument; a stale aggregate revision returns Conflict. Other keys are preserved.
     * zh_CN: 在 Database 执行域原子保存 100 至 200、步长 25 的值并返回已提交快照。参数无效返回 InvalidArgument，
     * 聚合修订号过期返回 Conflict，保留其他键。
     */
    [[nodiscard]] domain::Result<FontScaleSnapshot> set_font_scale(int percent, std::int64_t expectedRevision);

    /** en: On Database, atomically save theme, motion and accessibility mode against the settings revision, preserving font size.
     * Invalid enums fail with InvalidArgument; a stale revision fails with Conflict without changing any value.
     * zh_CN: 在 Database 执行域按照设置修订号原子保存主题、动效与无障碍模式，保留字号。无效枚举返回 InvalidArgument；
     * 修订过期返回 Conflict，各值均不改变。 */
    [[nodiscard]] domain::Result<FontScaleSnapshot> set_appearance(domain::AppearancePreferences preferences,
                                                                   std::int64_t                  expectedRevision);

    /** en: On Database, read the saved per-track offset in milliseconds. Returns zero for an existing track
     * with no custom offset, NotFound for an unknown track, or an error on read failure.
     * zh_CN: 在 Database 执行域读取曲目的毫秒偏移。现存曲目未设置时返回零，未知曲目返回 NotFound，读取失败返回错误。 */
    [[nodiscard]] domain::Result<std::int32_t> load_lyrics_offset(domain::TrackId track) const;

    /** en: On Database, atomically save an existing track's offset in the inclusive range ±10000 ms.
     * Returns InvalidArgument outside the range and NotFound for an unknown track; failures do not replace the old offset.
     * zh_CN: 在 Database 执行域原子保存现存曲目的偏移，允许 ±10000 毫秒（含端点）。越界返回 InvalidArgument，
     * 曲目未知返回 NotFound；失败时不覆盖旧偏移。 */
    [[nodiscard]] domain::Result<void> set_lyrics_offset(domain::TrackId track, std::int32_t offsetMs);

    /** en: On Database, read preferences, favorites and the requested recent plays in one snapshot.
     * A missing preference means enabled. Errors do not produce a partial view.
     * zh_CN: 在 Database 域读取同一快照中的偏好、收藏及指定形式的最近播放。缺少偏好时默认开启，失败不返回部分视图。 */
    [[nodiscard]] domain::Result<domain::LocalLibrarySnapshot>
    load_local_library(RecentPlayView view = RecentPlayView::Events) const;

    /** en: On Database, idempotently set membership by saved track ID and return the requested committed view.
     * Adding an unknown track fails, removing an absent favorite succeeds.
     * zh_CN: 在 Database 域按已保存曲目标识幂等设置收藏，返回指定的已提交视图。添加未知曲目失败，移除不存在的收藏成功。 */
    [[nodiscard]] domain::Result<domain::LocalLibrarySnapshot>
    set_local_favorite(domain::TrackId track, bool favorite, RecentPlayView view = RecentPlayView::Events);

    /** en: On Database, commit the preference and return the requested view without deleting history.
     * A stale settings revision returns Conflict.
     * zh_CN: 在 Database 域提交偏好并返回指定视图，保留已有历史。设置修订号过期时返回 Conflict。 */
    [[nodiscard]] domain::Result<domain::LocalLibrarySnapshot>
    set_play_history_enabled(bool enabled, std::int64_t expectedRevision, RecentPlayView view = RecentPlayView::Events);

    /** en: On Database, clears only play history and returns the committed view.
     * zh_CN: 在 Database 执行域仅清空播放历史，返回已提交视图。 */
    [[nodiscard]] domain::Result<domain::LocalLibrarySnapshot> clear_play_history();

    /** en: Read the host's committed intent on Database. No row means the caller's default applies.
     * Empty IDs, malformed rows and read failures return errors. No worker or slot is created.
     * zh_CN: 在 Database 域读取已提交的宿主意图。没有记录时由调用方采用默认值。
     * 空标识、损坏的记录和读取失败均返回错误。不创建 Worker 或版本槽。 */
    [[nodiscard]] domain::Result<std::optional<PluginActivation>>
    load_plugin_activation(const domain::PluginId& id) const;

    /** en: On Database under the instance lock, persist intent for an already authenticated plugin.
     * Bind the supplied key on first write, reject replacement and preserve version slots and private storage.
     * Return success only after commit. The host must verify the package again before enabling it.
     * zh_CN: 持有实例锁时在 Database 域保存已经认证的插件的启停意图。
     * 首次写入绑定所给公钥，拒绝换钥，保留版本槽与私有存储。只在提交后返回成功，启用前宿主须重新验签。 */
    [[nodiscard]] domain::Result<void> set_plugin_activation(const domain::PluginId& id,
                                                             const PluginActivation& activation);

    /** en: Read both slots on Database. Reject missing bindings, wrong pins or inconsistent installations.
     * zh_CN: 在 Database 域读取双槽，拒绝未绑定、公钥不符或安装记录不一致的状态。 */
    [[nodiscard]] domain::Result<PluginSlots> load_plugin_slots(const domain::PluginId&              id,
                                                                const std::array<unsigned char, 32>& pin) const;

    /** en: Under the instance lock on Database, publish an already verified and staged package.
     * The host authenticates the key, metadata and safe version segment before calling. Pass the reverified
     * previous package for rollback. Reject stale snapshots, identity changes and storage errors atomically.
     * Keep activation intent and private data. FirstInstall binds and enables a new installation in the same
     * transaction with empty expected slots. Success means committed, not a running session.
     * zh_CN: 持实例锁在 Database 域发布已验签落盘的包，宿主须先确认公钥、元数据及安全版本路径段。
     * 回滚时传入重新验签的上一版本。快照过期、身份变化或存储错误时原子失败。
     * 保留启停意图和私有数据。FirstInstall 传入空槽，在同一事务内为新安装绑定公钥并默认启用。
     * 成功仅表明已提交，不表示会话已启动。 */
    [[nodiscard]] domain::Result<void> switch_plugin_version(const domain::PluginId&              id,
                                                             const std::array<unsigned char, 32>& pin,
                                                             const PluginSlots& expected, const PluginVersion& package,
                                                             PluginBinding binding = PluginBinding::Existing);

    /** en: On Database, records a first accepted frame once per session when history is enabled and the public
     * source matches the saved track. Otherwise succeeds without inserting. Keeps the newest 10,000 plays.
     * zh_CN: 在 Database 执行域于历史开启且公共来源匹配已保存曲目时，按会话记录一次已接纳的首帧。
     * 其他情况直接返回成功，保留最近一万次播放。 */
    [[nodiscard]] domain::Result<void> record_local_play(domain::PlaybackSessionId session, domain::TrackId track,
                                                         domain::SourceId source);

    /**
     * en: On the Database domain reads owned bytes, or nullopt for a missing key in an authorized scope.
     * Denied access and corrupt/incomplete reads return errors, not missing values.
     * zh_CN: 在 Database 执行域读取自有字节；已授权空间内缺键返回 nullopt。未授权、坏数据或不完整读取返回错误。
     */
    [[nodiscard]] domain::Result<std::optional<std::vector<std::byte>>>
    get_plugin_storage(const PluginStorageScope& scope, std::string_view key) const;

    /**
     * en: Returns owned keys in byte order for a literal byte prefix (empty matches all), under the same read rules.
     * zh_CN: 遵循相同读取规则，按字节顺序返回匹配字面字节前缀的自有键列表；空前缀匹配全部。
     */
    [[nodiscard]] domain::Result<std::vector<std::string>> list_plugin_storage(const PluginStorageScope& scope,
                                                                               std::string_view          prefix) const;

    /**
     * en: On the Database domain borrows changes for this call only. Applies them in order in one transaction;
     * each value is at most 256 KiB, final scope size and key count must fit the manifest. Quota rejection is
     * StorageFailure with safeDetails.reason=StorageQuotaExceeded. Never installs plugins or switches slots.
     * zh_CN: 在 Database 执行域仅为本次调用借用变更，按序在一个事务内执行。单值不超过 256 KiB，最终字节数和
     * 键数不得超出 Manifest。超限返回 StorageFailure，safeDetails.reason=StorageQuotaExceeded。不安装插件或切槽。
     */
    [[nodiscard]] domain::Result<void> apply_plugin_storage(const PluginStorageScope&            scope,
                                                            std::span<const PluginStorageChange> changes);

    /** en: On Database, reads the fixed queue, its current checkpoint and public source selection in one snapshot.
     * Malformed queue rows return StorageFailure; invalid hints are omitted without changing stored data.
     * zh_CN: 在 Database 域从同一快照读取固定队列及当前项的检查点和公共来源选择。队列数据损坏时返回
     * StorageFailure；无效提示不返回，也不修改已存数据。 */
    [[nodiscard]] domain::Result<LocalQueueSnapshot> load_local_queue() const;

    /** en: On Database, atomically saves options and shuffle order under the queue revision. Modes advance the revision;
     * volume/mute preserve it and all checkpoints. Rejected writes return the original error and keep the old state.
     * zh_CN: 在 Database 域按队列修订原子保存设置及随机顺序；模式递增修订，音量／静音保留修订和检查点。
     * 写入被拒返回原始错误并保留旧状态。 */
    [[nodiscard]] domain::Result<LocalQueueSnapshot>
    update_local_playback_options(domain::PlaybackOptionsPatch patch, domain::AggregateRevision expectedRevision,
                                  domain::SteadyTimePoint deadline, domain::CancellationView cancellation = {});

    /** en: On Database, borrow a nonempty literal query and trusted public Provider context for this call.
     * Match title (fallback display name), artist or album. Pass the previous page's next_ for the same query.
     * Invalid text or limits outside 1–100 return InvalidArgument, missing or private scope returns Forbidden.
     * Each page rechecks authorization. Cancellation, deadline or storage errors discard the entire page.
     * zh_CN: 在 Database 域内仅本次调用借用非空字面关键词和可信的公共音源上下文。
     * 匹配标题（缺失时用显示文件名）、艺术家或专辑。续查传入同一查询上页的 next_。
     * 文本无效或页长超出 1～100 返回 InvalidArgument，缺少音源或携带账号返回 Forbidden。
     * 每页重新检查授权，取消、超时或存储错误均丢弃整页。 */
    [[nodiscard]] domain::Result<LocalSearchPage>
    search_local_sources(std::string_view query, std::uint32_t limit, const domain::OperationContext& request,
                         std::optional<domain::LocalAssetId> after = std::nullopt) const;

    /** en: On Database, use a public Provider context and recheck the selected active asset in the queue
     * transaction. Reuse its original track and source, select the fresh entry and clear the checkpoint.
     * A stale revision returns Conflict. Missing authorization, cancellation or failure leaves the queue unchanged.
     * zh_CN: 在 Database 域使用公共音源上下文，在队列事务中重验选中的活动资产。复用原曲目和来源，
     * 选中新队列项并清除检查点。修订过期返回 Conflict。授权失效、取消或失败均不改变队列。 */
    [[nodiscard]] domain::Result<LocalQueueSnapshot> play_local_source(domain::LocalAssetId            stable,
                                                                       domain::QueueItemId             item,
                                                                       domain::AggregateRevision       expected,
                                                                       const domain::OperationContext& current);

    /** en: Read the last public source of an existing favorite for this provider on Database. Identifiers grant no access.
     * zh_CN: 在 Database 域读取现存收藏在指定音源下最新的公共来源；标识不授予访问权限。 */
    [[nodiscard]] domain::Result<LocalQueueSelection> local_favorite_source(domain::TrackId           track,
                                                                            const domain::ProviderId& owner) const;

    /** en: Attach an explicitly authorized new asset to an existing favorite without changing any queue row or checkpoint.
     * On Database, return the committed queue for delivery, or roll back on cancellation, stale favorite or write failure.
     * zh_CN: 在 Database 域将用户明确授权的新资产关联至现有收藏，不改队列项或检查点。返回已提交队列，取消、收藏消失或写入失败时回滚。 */
    [[nodiscard]] domain::Result<LocalQueueSnapshot>
    reselect_local_favorite(domain::TrackId track, domain::LocalAssetId asset, const domain::ProviderId& owner,
                            domain::AggregateRevision expectedRevision, const domain::OperationContext& request);

    /** en: On Database, atomically inserts a new track, public source and queue row for an active asset owned by
     * owner. PlayNow selects the new row and clears the old checkpoint; Next inserts after current (or appends
     * without an anchor); Append only appends. Returns the committed queue. Stale revisions return Conflict.
     * Favorite modes reuse the existing track and recheck its latest source. List and shuffle orders are updated together; deadline/cancellation are checked before mutation and commit.
     * PlayNow also accepts a borrowed ordered tail of active assets. The entire batch commits at one revision
     * or rolls back, with the first item selected in both normal and shuffle order.
     * Optional borrowed metadata must cover the whole batch in order. Up to 32 nonempty artists and
     * 1024 bytes per field. Invalid inputs return InvalidArgument. Favorites retain existing tags.
     * zh_CN: 在 Database 域为 owner 的活动资产原子新建曲目、公共来源及队列项。PlayNow 选中新项并清除旧检查点；
     * Next 插在当前项后（无锚点则追加），Append 只追加。返回已提交队列；旧修订号返回 Conflict。
     * 收藏模式复用已有曲目并复核最新来源。同时维护列表及随机顺序；变更前和提交前检查截止时间及取消。
     * PlayNow 可借用有序的后续活动资产。整批在同一修订号提交或回滚，列表和随机顺序均选中首项。
     * 可选的借用元数据须按顺序覆盖整批，最多 32 位非空艺术家，各字段不超过 1024 字节。
     * 输入不合规返回 InvalidArgument。收藏保留已有标签。 */
    [[nodiscard]] domain::Result<LocalQueueSnapshot> insert_local_playback(
        const LocalQueueItem& item, domain::LocalAssetId asset, domain::SourceId source,
        const domain::ProviderId& owner, domain::AggregateRevision expectedRevision, domain::SteadyTimePoint deadline,
        domain::CancellationView cancellation = {}, LocalQueueInsertMode mode = LocalQueueInsertMode::PlayNow,
        std::span<const domain::LocalAssetId> following = {}, std::span<const LocalTrackMetadata> metadata = {});

    /** en: On Database, atomically clear the local queue and checkpoint, retaining options and library data.
     * A stale revision returns Conflict. Cancellation or failure rolls back the write.
     * zh_CN: 在 Database 域原子清空本地队列和检查点，保留选项和资料库。修订过期返回 Conflict，取消或失败时回滚。 */
    [[nodiscard]] domain::Result<LocalQueueSnapshot> clear_local_queue(domain::AggregateRevision expectedRevision,
                                                                       domain::SteadyTimePoint   deadline,
                                                                       domain::CancellationView  cancellation = {});

    /** en: On Database, optionally removes one entry, compacts list order and selects the caller's target atomically.
     * A target must exist after removal. Only a change of current clears its checkpoint. An unchanged selection
     * without removal is a no-op. Returns the committed view; a stale revision returns Conflict. Remaining entries retain their relative shuffle order.
     * zh_CN: 在 Database 域原子删除可选队列项、压紧列表顺序并选中调用方指定的目标。目标须在删除后仍存在；
     * 只在当前项改变时清除检查点。仅选择已有当前项时不写入。返回已提交视图；旧修订号返回 Conflict。随机顺序保留其余项的相对次序。 */
    [[nodiscard]] domain::Result<LocalQueueSnapshot>
    edit_local_queue_selection(std::optional<domain::QueueItemId> current, std::optional<domain::QueueItemId> removed,
                               domain::AggregateRevision expectedRevision, domain::SteadyTimePoint deadline,
                               domain::CancellationView cancellation = {});

    /** en: On Database, upserts the verified current item's checkpoint or clears it for nullopt, without changing
     * queue revision. Stale item or revision returns Conflict; invalid edition or unrelated source is rejected.
     * Checks cancellation and deadline before starting and before committing; the write lock may block.
     * zh_CN: 在 Database 域写入已核验的当前项检查点，nullopt 清除。队列修订号不变；当前项或修订号过时返回 Conflict，
     * 拒绝无效版本或不相关来源。开始及提交前检查取消和截止时间；获取写锁时可能阻塞。 */
    [[nodiscard]] domain::Result<void>
    save_local_queue_checkpoint(const LocalQueueItem& item, domain::AggregateRevision expectedRevision,
                                const std::optional<LocalQueueCheckpoint>& checkpoint, domain::SteadyTimePoint deadline,
                                domain::CancellationView cancellation = {});

    /** en: On Database, replaces the fixed queue and current item in one transaction. Items borrow existing track
     * IDs for the duration of the call and must have distinct item IDs; current must belong to items.
     * Retained IDs must keep their track. Stale revision returns Conflict.
     * This slice rejects replacement while shuffle is enabled or a playback checkpoint exists (InvalidState).
     * zh_CN: 在 Database 域一次事务替换固定队列与当前项。调用期间借用已有曲目 ID，自身 ID 不可重复；当前项须在队列内，保留项不可换曲目。
     * 旧修订号返回 Conflict。本切片不替换启用随机播放或已有播放检查点的队列（InvalidState）。 */
    [[nodiscard]] domain::Result<domain::AggregateRevision>
    replace_local_queue(std::span<const LocalQueueItem> items, std::optional<domain::QueueItemId> current,
                        domain::AggregateRevision expectedRevision);

    /** en: On Database, saves an inactive selection under a new ID. A repeated ID returns Conflict.
     * zh_CN: 在 Database 域以新 ID 保存未激活选件。重复 ID 返回 Conflict。 */
    [[nodiscard]] domain::Result<void> stage_local_asset(domain::LocalAssetId asset, const domain::ProviderId& owner,
                                                         const LocalAssetSelection& selection);

    /** en: On Database, returns owned metadata only for an active asset belonging to owner. The caller must
     * revalidate file identity before issuing references or opening a stream.
     * zh_CN: 在 Database 域仅返回归属匹配且已激活的自有元数据。签发引用或开流前，调用方须重新核验文件身份。 */
    [[nodiscard]] domain::Result<LocalAssetSelection> load_active_local_asset(domain::LocalAssetId      asset,
                                                                              const domain::ProviderId& owner) const;

    /** en: On Database, checks for a committed denial by stable ID without accessing the selected file.
     * zh_CN: 在 Database 域按稳定 ID 检查已提交的拒绝状态，不访问选中的文件。 */
    [[nodiscard]] domain::Result<bool> local_asset_revoked(domain::LocalAssetId      asset,
                                                           const domain::ProviderId& owner) const;

    /** en: On Database, applies an owner-checked transition atomically. Revocation first records a denial, then
     * FinishRevocation removes path and identity while retaining an idempotent tombstone.
     * zh_CN: 在 Database 域核对归属并原子迁移状态。撤销先记录拒绝；FinishRevocation 清除路径和身份，保留幂等墓碑。 */
    [[nodiscard]] domain::Result<void> change_local_asset(domain::LocalAssetId asset, const domain::ProviderId& owner,
                                                          LocalAssetChange change);

    /**
     * en: Releases the owned connection on the Database execution domain.
     * zh_CN: 在 Database 执行域上释放独占连接。
     */
    ~DatabaseService();
    DatabaseService(const DatabaseService&)            = delete;
    DatabaseService& operator=(const DatabaseService&) = delete;

private:
    struct Impl;
    explicit DatabaseService(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} /* namespace tone_ferry::core::data */
