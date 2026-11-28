# SQLite 数据模型与 Repository 设计

**版本：** V1.4 Arch Linux 基线补充  
**模块顺序：** 05 号模块  
**依赖：** 12、14、17、18、19、20  
**目标：** 冻结 SQLite 数据模型、Repository 边界、事务、迁移、队列恢复、本地文件身份和数据库损坏恢复规则。

## 1. 设计范围

本模块覆盖 DatabaseService、SQLite 连接、Repository、Entity 映射、迁移和用户数据恢复。插件存储也通过 DatabaseService 执行，但使用独立的 PluginId 和键空间。

凭证由 OS Secure Storage 或平台 CredentialStore 管理。密码、验证码、Cookie、Token、SecretHandle、临时播放地址、`streamRef` 和媒体字节不进入 SQLite。

## 2. 冻结决策

| 主题 | 决策 |
|---|---|
| 数据库位置 | 使用 XDG 数据目录下的 `toneferry.db`，配置目录和缓存目录分别管理 |
| UUID | 内部 UUID 以小写规范文本存储，外部平台稳定 ID 与 ProviderId 成对存储 |
| 连接 | DatabaseService 独占连接和事务，Repository 不持有 SQLite 句柄 |
| SQLite | 使用 WAL、foreign_keys、busy_timeout 和完整同步模式 |
| 事务 | 状态修改、队列批量操作、账号状态、插件版本槽和迁移使用明确事务 |
| 事件 | 事务提交后再发布 Core 事件。提交失败不发布状态变化事件 |
| 队列 | 队列项、当前项、位置、模式和音量在同一队列快照中恢复，重启默认暂停 |
| 本地文件 | 保存用户明确选择的文件身份和定位信息，恢复时重新校验并生成短期引用 |
| 缓存 | 数据库只保存缓存元数据和索引，响应正文与媒体流使用受控缓存目录 |
| 备份 | 迁移和关键升级前创建一致性备份，恢复不自动执行降级迁移 |
| 损坏 | 启动时执行完整性检查。恢复失败时进入只读诊断模式并保留原文件 |

## 3. 数据目录和文件权限

```text
$XDG_CONFIG_HOME/toneferry/
├── config.toml
└── trust-roots/

$XDG_DATA_HOME/toneferry/
├── toneferry.db
├── toneferry.db-wal
├── toneferry.db-shm
├── backups/
├── plugins/
└── diagnostics/

$XDG_CACHE_HOME/toneferry/
├── http-public/
├── http-private/
└── artwork/
```

配置、数据库、备份和插件目录由当前用户拥有，目录权限使用 0700，数据库和备份文件使用 0600。Cache 目录可以按用户权限创建，但不能存储凭证和长期有效的签名播放地址。

## 4. DatabaseService

### 4.1 连接初始化

DatabaseService 在自己的执行域打开唯一写连接。初始化顺序如下：

```sql
PRAGMA foreign_keys = ON;
PRAGMA journal_mode = WAL;
PRAGMA synchronous = FULL;
PRAGMA busy_timeout = 3000;
PRAGMA temp_store = MEMORY;
PRAGMA trusted_schema = OFF;
```

启动时读取 `schema_meta`，执行必要迁移，再运行 `PRAGMA quick_check`。发布构建和升级流程额外运行 `PRAGMA integrity_check`。

### 4.2 线程和调用规则

- UI、Provider、AudioRuntime 和普通 Application Service 不打开 SQLite 连接。
- Repository 请求以值类型 DTO 入队 DatabaseService。
- 数据库执行期间不调用网络、JS、FFmpeg、UI 回调或 CredentialStore。
- 事务结束后才向调用方返回结果。
- 写操作按队列顺序执行，读操作可以在同一个数据库执行域中批量处理。
- 关闭流程先停止新写入，再完成当前事务，最后执行 WAL checkpoint。

### 4.3 事务 API

```cpp
class DatabaseService {
public:
    template <typename Fn>
    Result<std::invoke_result_t<Fn, Transaction&>> transaction(Fn&& fn);

    Result<void> checkpoint(CheckpointMode mode);
    Result<DatabaseHealth> health() const;
};
```

事务回调只能访问 Transaction 和 Repository 内部映射，不可以保存 Transaction 引用或把它交给异步任务。

## 5. 数据模型

以下 SQL 用于说明字段和约束，具体 ormpp Entity 必须与该模型保持一一对应。

### 5.1 元数据和设置

```sql
CREATE TABLE schema_meta (
    key TEXT PRIMARY KEY,
    value TEXT NOT NULL
);

CREATE TABLE settings (
    key TEXT PRIMARY KEY,
    value_json TEXT NOT NULL,
    revision INTEGER NOT NULL,
    updated_at TEXT NOT NULL
);
```

`settings` 只保存普通应用设置，例如音量、输出设备选择、主题、语言和播放模式。凭证引用可以保存为不透明标识，凭证内容由 CredentialStore 管理。

### 5.2 曲目和来源

初始迁移按依赖顺序创建 `accounts`、`tracks`、`track_artists` 和 `track_sources`。后续迁移使用显式外键检查，不能依赖 SQLite 忽略未创建目标表的行为。

```sql
CREATE TABLE tracks (
    track_id TEXT PRIMARY KEY,
    title TEXT NOT NULL,
    duration_ms INTEGER,
    isrc TEXT,
    album_title TEXT,
    album_external_id TEXT,
    cover_art_ref TEXT,
    lyrics_ref TEXT,
    version_json TEXT NOT NULL,
    created_at TEXT NOT NULL,
    updated_at TEXT NOT NULL
);

CREATE TABLE track_artists (
    track_id TEXT NOT NULL REFERENCES tracks(track_id) ON DELETE CASCADE,
    artist_index INTEGER NOT NULL,
    display_name TEXT NOT NULL,
    external_id TEXT,
    PRIMARY KEY (track_id, artist_index)
);

CREATE TABLE track_sources (
    source_id TEXT PRIMARY KEY,
    track_id TEXT NOT NULL REFERENCES tracks(track_id) ON DELETE CASCADE,
    provider_id TEXT NOT NULL,
    account_id TEXT REFERENCES accounts(account_id) ON DELETE SET NULL,
    stable_id TEXT NOT NULL,
    quality_json TEXT NOT NULL,
    match_json TEXT NOT NULL,
    capabilities_json TEXT NOT NULL,
    availability TEXT NOT NULL,
    revision INTEGER NOT NULL,
    updated_at TEXT NOT NULL,
    UNIQUE(provider_id, account_id, stable_id)
);
```

`track_sources` 保存来源候选和匹配证据，不保存 URL、Cookie、Token、`streamRef` 或签名头。账号注销后，来源记录可以保留，但 availability 更新为 LoginRequired 或 TemporarilyUnavailable。

### 5.3 队列

```sql
CREATE TABLE queue_state (
    queue_id TEXT PRIMARY KEY,
    revision INTEGER NOT NULL,
    current_item_id TEXT,
    repeat_mode TEXT NOT NULL,
    shuffle INTEGER NOT NULL,
    volume REAL NOT NULL,
    muted INTEGER NOT NULL,
    last_position_ms INTEGER NOT NULL,
    updated_at TEXT NOT NULL
);

CREATE TABLE queue_items (
    queue_id TEXT NOT NULL REFERENCES queue_state(queue_id) ON DELETE CASCADE,
    item_id TEXT PRIMARY KEY,
    track_id TEXT NOT NULL REFERENCES tracks(track_id) ON DELETE RESTRICT,
    selected_source_id TEXT REFERENCES track_sources(source_id) ON DELETE SET NULL,
    origin TEXT NOT NULL,
    position INTEGER NOT NULL,
    unavailable INTEGER NOT NULL,
    last_error_json TEXT,
    added_at TEXT NOT NULL,
    UNIQUE(queue_id, position)
);

CREATE INDEX queue_items_order_idx ON queue_items(queue_id, position);
```

首版只使用一个固定 `queue_id`。保留该字段可以让后续支持多个播放列表而不改变队列项主键。

队列修改、当前项变化、播放模式变化、音量和位置保存都在同一事务中完成。位置更新使用节流策略，暂停、seek 完成、切歌和正常退出必须立即保存。

### 5.4 收藏和历史

```sql
CREATE TABLE favorites (
    track_id TEXT PRIMARY KEY REFERENCES tracks(track_id) ON DELETE CASCADE,
    created_at TEXT NOT NULL,
    updated_at TEXT NOT NULL
);

CREATE TABLE play_history (
    history_id TEXT PRIMARY KEY,
    track_id TEXT NOT NULL REFERENCES tracks(track_id) ON DELETE RESTRICT,
    source_id TEXT REFERENCES track_sources(source_id) ON DELETE SET NULL,
    started_at TEXT NOT NULL,
    ended_at TEXT,
    listened_ms INTEGER NOT NULL,
    completion REAL NOT NULL,
    result TEXT NOT NULL
);

CREATE INDEX play_history_started_idx ON play_history(started_at DESC);
```

收藏是本地实体，不代表 Provider 歌单同步。播放历史按时间追加，清理不影响队列和收藏。

### 5.5 账号摘要

```sql
CREATE TABLE accounts (
    account_id TEXT PRIMARY KEY,
    provider_id TEXT NOT NULL,
    display_name TEXT,
    profile_json TEXT NOT NULL,
    auth_state TEXT NOT NULL,
    auth_epoch INTEGER NOT NULL,
    credential_ref TEXT,
    permissions_json TEXT NOT NULL,
    is_default INTEGER NOT NULL,
    created_at TEXT NOT NULL,
    updated_at TEXT NOT NULL,
    UNIQUE(provider_id, account_id)
);

CREATE INDEX accounts_provider_idx ON accounts(provider_id);
```

`credential_ref` 只是 CredentialStore 的不透明引用。账号表不能保存 Token、Cookie、刷新令牌、授权码和原始登录响应。

### 5.6 本地文件授权

```sql
CREATE TABLE local_assets (
    asset_id TEXT PRIMARY KEY,
    provider_id TEXT NOT NULL,
    display_name TEXT NOT NULL,
    path_hint TEXT NOT NULL,
    device_id TEXT,
    inode TEXT,
    file_size INTEGER,
    modified_ns INTEGER,
    content_fingerprint TEXT,
    media_identity_json TEXT NOT NULL,
    authorization_state TEXT NOT NULL,
    created_at TEXT NOT NULL,
    updated_at TEXT NOT NULL
);
```

`path_hint` 用于用户重新选择提示。宿主恢复播放前检查设备号、inode、大小、修改时间和可选内容指纹。符号链接先解析并重新确认用户授权。文件身份不匹配时保留记录并进入 Missing 或 Replaced 状态。

### 5.7 插件和插件存储

```sql
CREATE TABLE plugins (
    plugin_id TEXT PRIMARY KEY,
    active_version TEXT,
    previous_version TEXT,
    state TEXT NOT NULL,
    package_digest TEXT,
    signer_key_id TEXT,
    manifest_json TEXT NOT NULL,
    installed_at TEXT NOT NULL,
    updated_at TEXT NOT NULL
);

CREATE TABLE plugin_versions (
    plugin_id TEXT NOT NULL REFERENCES plugins(plugin_id) ON DELETE CASCADE,
    version TEXT NOT NULL,
    package_path TEXT NOT NULL,
    package_digest TEXT NOT NULL,
    manifest_json TEXT NOT NULL,
    health_state TEXT NOT NULL,
    installed_at TEXT NOT NULL,
    PRIMARY KEY (plugin_id, version)
);

CREATE TABLE plugin_storage (
    plugin_id TEXT NOT NULL,
    storage_version TEXT NOT NULL,
    key TEXT NOT NULL,
    value_blob BLOB NOT NULL,
    value_size INTEGER NOT NULL,
    updated_at TEXT NOT NULL,
    PRIMARY KEY (plugin_id, key)
);
```

插件包本体保存在版本目录，数据库保存摘要、路径和状态。插件存储使用 PluginId 隔离，Manifest 的配额由 Repository 在事务中校验。

### 5.8 缓存和诊断索引

```sql
CREATE TABLE cache_entries (
    cache_key TEXT PRIMARY KEY,
    partition TEXT NOT NULL,
    provider_id TEXT,
    account_id TEXT,
    auth_epoch INTEGER,
    purpose TEXT NOT NULL,
    body_path TEXT,
    body_digest TEXT,
    content_type TEXT,
    expires_at TEXT,
    size_bytes INTEGER NOT NULL,
    created_at TEXT NOT NULL,
    last_accessed_at TEXT NOT NULL
);

CREATE TABLE diagnostic_index (
    diagnostic_id TEXT PRIMARY KEY,
    kind TEXT NOT NULL,
    path TEXT NOT NULL,
    created_at TEXT NOT NULL,
    expires_at TEXT,
    size_bytes INTEGER NOT NULL
);
```

`cache_entries` 不保存媒体播放正文和认证资料。缓存文件由 CacheService 管理，数据库只记录索引和清理所需的元数据。

## 6. Repository 接口

Repository 对 Domain 返回 17 规定的 DTO。Entity、SQLite 类型和 JSON 序列化细节保留在 Infrastructure。

```cpp
class QueueRepository {
public:
    Result<QueueSnapshot> loadSnapshot();
    Result<QueueSnapshot> replace(const QueueSnapshot&, AggregateRevision expected);
    Result<QueueSnapshot> apply(QueueCommand, AggregateRevision expected);
};

class TrackRepository {
public:
    Result<void> upsertTracks(std::span<const UnifiedTrack>);
    Result<std::optional<UnifiedTrack>> find(TrackId);
    Result<std::vector<TrackSource>> sources(TrackId);
};

class AccountRepository {
public:
    Result<AccountList> list();
    Result<void> updateState(AccountId, AccountStatePatch, AggregateRevision expected);
};

class PluginRepository {
public:
    Result<PluginViewState> load(PluginId);
    Result<void> installVersion(PluginInstallRecord);
    Result<void> activate(PluginId, std::string version, AggregateRevision expected);
    Result<void> rollback(PluginId, AggregateRevision expected);
};

class LocalAssetRepository {
public:
    Result<LocalAssetRecord> saveSelection(LocalAssetRecord);
    Result<std::optional<LocalAssetRecord>> find(LocalAssetId);
    Result<void> updateAuthorization(LocalAssetId, AuthorizationState);
};
```

所有修改方法都携带 expected revision 或幂等键。revision 不匹配时返回 Conflict，Application Service 重新读取快照后决定是否重试。

## 7. 事务边界

### 7.1 队列事务

以下操作使用一个事务：

- 插入、删除、移动和批量排序队列项
- 更新当前项、播放模式、shuffle、音量和静音
- 更新当前位置和当前项错误状态
- 保存完成记录并选择下一项

事务提交后，PlayerService 发布 QueueChanged 或 PlaybackChanged。事务失败时不发布新快照。

### 7.2 账号事务

账号状态、authEpoch、默认账号和凭证引用更新在同一事务中完成。CredentialStore 写入成功后才提交引用。凭证写入成功而数据库提交失败时，AccountService 保留孤立凭证标记并在下次清理。

注销事务先递增 authEpoch，再标记账号状态，最后使私有缓存索引不可读。网络和缓存清理在事务提交后异步执行。

### 7.3 插件事务

插件安装记录、版本状态、active/previous 槽和迁移版本在同一事务中更新。文件移动和数据库提交采用 staging、fsync、原子 rename 和最终提交顺序。任何阶段失败时 active 仍指向旧版本。

### 7.4 诊断和缓存

诊断索引和缓存索引可以单独事务。网络请求、JS 调用、音频输出和 UI 回调不能持有数据库事务。

## 8. 迁移

### 8.1 迁移记录

`schema_meta` 保存 `database_schema`、`last_migration`、`created_by_app_version` 和 `last_backup`。迁移文件使用单调编号：

```text
migrations/
├── 0001_initial.sql
├── 0002_queue_revision.sql
├── 0003_plugin_versions.sql
└── 0004_local_asset_identity.sql
```

每个迁移包含前置版本、目标版本、校验摘要和可重复执行保护。迁移只向前进行，不自动执行 down migration。

### 8.2 启动迁移流程

```text
打开数据库
  → 检查文件权限
  → integrity_check
  → 创建一致性备份
  → 执行待迁移事务
  → 校验表、索引和外键
  → 写入 schema_meta
  → 运行最小读取测试
  → 允许 Application Service 启动
```

迁移失败时回滚当前事务并保留原数据库。连续失败时恢复最近一次备份到新文件，先以只读模式验证，再由用户操作替换活动数据库。

### 8.3 兼容读取

新增列必须提供默认值或迁移填充。枚举字段在读取时遇到未知值返回兼容错误并保留原始记录。字段改名必须同时更新 Entity、DTO、迁移和旧库测试。

## 9. 队列恢复和崩溃恢复

启动恢复顺序如下：

1. 读取并校验 queue_state 和 queue_items 的 revision。
2. 若当前项不存在，把 current 置为空并标记诊断。
3. 远程来源只使用 Provider、账号和稳定 ID 重新解析。
4. 本地资产重新校验文件身份和权限。
5. 恢复队列、播放模式、音量和最后可听位置。
6. PlaybackState 设为 Paused，等待用户继续。
7. 用户点击继续后才创建新的 PlaybackSessionId 和 generation。

保存位置使用节流和关键节点双重策略。播放中每 2 秒保存一次位置，暂停、seek 完成、切歌、自然结束和正常退出立即保存。崩溃时允许丢失最近一次周期位置，但不能破坏队列顺序和当前项。

## 10. 数据保留和清理

首版默认策略如下：

- 播放历史保留 10,000 条。
- 诊断索引默认保留 30 天。
- 缓存索引按 TTL、容量和最近访问时间清理。
- 插件 previous 版本至少保留一个可回滚版本。
- 本地资产记录在用户删除授权前保留状态和显示名。
- 收藏和队列不因缓存清理、账号注销或插件停用自动删除。

清理任务在低优先级数据库事务中执行，不能长时间阻塞播放状态保存。

## 11. 损坏和恢复

### 11.1 检测

启动和升级时检查：

- SQLite integrity_check
- schema_meta 与实际表结构
- 外键一致性
- queue_state 与 queue_items revision
- 插件 active/previous 路径和 packageDigest
- cache_entries 与缓存文件存在性

### 11.2 恢复等级

```text
Level 0 重新打开 WAL 并完成 checkpoint
Level 1 从最近一致性备份恢复
Level 2 导出可读表并创建新数据库
Level 3 进入只读诊断模式，保留原文件等待用户处理
```

恢复过程中不覆盖原数据库。导出过程跳过敏感字段和不可解析的临时引用。凭证恢复由 CredentialStore 独立处理。

## 12. ORM 和 DTO 约束

- ormpp Entity 只存在 Repository 和 Infrastructure。
- Domain DTO 使用强类型 ID、枚举和 `std::optional`。
- JSON 字段只用于版本化的扩展数据，核心查询字段保持独立列。
- JSON 读取失败时保留记录并返回结构化 StorageFailure。
- Entity 字段顺序不能作为序列化协议。
- 任何自动生成 SQL 都必须经过迁移和参数绑定检查。

## 13. 契约验收

| ID | 场景 | 必须观察到 |
|---|---|---|
| DB-01 | 空库启动和重复启动 | 创建完整 schema，迁移可重复，外键和 WAL 生效 |
| DB-02 | 队列插入、移动、删除、切歌和退出 | 队列顺序、current、位置、音量和模式保持一致 |
| DB-03 | 播放中崩溃后重启 | 队列和当前项可恢复，状态为 Paused，远程来源重新解析 |
| DB-04 | 本地文件替换、重命名、权限撤销和符号链接变化 | 文件身份状态正确，重新选择后生成新 playbackRef |
| DB-05 | 账号注销和迟到网络响应 | authEpoch 递增，旧私有缓存不可读，迟到响应不能回填 |
| DB-06 | 插件安装、升级、迁移失败和回滚 | active/previous 槽一致，旧版本继续可用，存储不半提交 |
| DB-07 | 数据库写入中断和 WAL 损坏 | 原数据库保留，恢复等级按顺序执行，结果进入诊断状态 |
| DB-08 | 并发 Repository 写入和 revision 冲突 | 事务串行，冲突返回 Conflict，不覆盖更新数据 |
| DB-09 | 敏感字段扫描 | SQLite、备份、缓存索引和诊断索引不含凭证、临时 URL 和 SecretHandle |
| DB-10 | 历史、缓存和诊断清理 | 清理按 TTL 和容量执行，不删除队列、收藏和有效插件版本 |
