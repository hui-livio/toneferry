# DBA 数据库专项评审与优化方案

**版本：** V1.4 Arch Linux 基线评审  
**评审对象：** 12 数据访问与持久化详细设计及其关联的 04、06、11、16 设计  
**结论：** SQLite 适合 ToneFerry 首版。当前模型可以作为基础，但需要明确数据分层、补齐约束和索引，并把备份、迁移和缓存一致性落到实现级规则。

## 1. DBA 总体判断

ToneFerry 是单用户 Arch 桌面播放器，数据量主要来自队列、收藏、播放历史、曲目元数据、账号摘要、插件状态和缓存索引。SQLite、单写入执行域、WAL 和 Repository 的方向合适。

首版不需要独立数据库服务器，也不需要把音频、封面和 HTTP 正文写进数据库。数据库应保存可恢复的业务状态和小型元数据，媒体正文和临时秘密使用文件系统、CredentialStore 或内存。

当前设计需要优先修正以下问题：

- track_sources.account_id 为 NULL 时，SQLite 的 UNIQUE 约束允许重复匿名来源。
- queue_state.current_item_id 没有外键约束，可能指向已删除的队列项。
- plugin_storage.storage_version 没有进入主键，版本并存时会互相覆盖。
- plugins.active_version 和 previous_version 没有约束到实际安装版本。
- 迁移设计有编号，但没有实际 0001 SQL、校验和和迁移表。
- 缓存文件和 SQLite 索引的崩溃一致性还没有写成协议。
- 当前时间字段使用文本，排序和范围查询建议统一使用 UTC Unix 毫秒。
- quality_json、match_json 和 capabilities_json 中有些字段会参与排序和筛选，不能全部隐藏在 JSON 中。

## 2. 哪些数据要存

### 2.1 持久化业务真相

| 数据 | 是否存储 | 推荐方式 |
|---|---|---|
| 应用设置 | 存 | settings 键值表，保存主题、音量、设备策略、语言和播放模式 |
| 队列 | 存 | queue_state + queue_items，事务更新 |
| 当前播放位置 | 存 | 放在当前 queue_item，暂停、seek、切歌和退出时立即保存 |
| 收藏 | 存 | 本地 favorites，关联 UnifiedTrack |
| 播放历史 | 存 | 追加写入 play_history，按数量和时间清理 |
| 曲目元数据 | 存 | tracks、artists、albums 和关联表 |
| Provider 来源候选 | 存 | track_sources，保存稳定 ID、匹配证据和能力摘要 |
| 账号摘要 | 存 | accounts，只保存展示信息、状态、权限摘要和 credentialRef |
| 本地文件授权 | 存 | local_assets，保存文件身份和用户选择状态 |
| 插件安装状态 | 存 | plugins、plugin_versions |
| 插件小型私有存储 | 存 | plugin_storage，按 PluginId 和版本隔离 |
| 缓存索引 | 存 | cache_entries，只保存缓存键、文件路径、TTL 和大小 |
| 诊断索引 | 存 | diagnostic_index，保存脱敏诊断文件索引 |

### 2.2 不应存储

以下内容不进入 SQLite、数据库备份、普通日志和插件存储：

- 密码、验证码、Cookie、Access Token、Refresh Token
- SecretHandle、原始认证响应和完整认证请求
- 临时播放 URL、签名 URL、Authorization 头和 streamRef
- 音频字节、PCM、完整 HTTP 响应正文和大型封面二进制
- JS Context、FFmpeg 上下文、Qt 对象和文件描述符
- 诊断包中的完整请求查询参数和本地文件完整路径

凭证进入 CredentialStore。HTTP 正文、封面和歌词正文进入受控文件缓存，SQLite 保存索引。

## 3. 推荐数据库拓扑

~~~text
$XDG_DATA_HOME/toneferry/toneferry.db
        │
        ├─ DatabaseService，单写入执行域
        ├─ Repository，Domain DTO 映射
        └─ SQLite WAL

$XDG_CACHE_HOME/toneferry/
        ├─ http-public/
        ├─ http-private/<provider>/<account>/<authEpoch>/
        └─ artwork/
~~~

首版使用一个用户级数据库、一个 DatabaseService 写入执行域和 WAL。读请求也经过 DatabaseService，避免 Repository 自行打开连接。

如果后续引入独立 Plugin Host 进程，插件 Host 通过 IPC DTO 访问 PluginApplicationService，不能直接打开数据库。

## 4. 关键模型优化

### 4.1 队列

建议把播放位置放在 queue_items.position_ms，并让 queue_state.current_item_id 具备外键约束。

~~~sql
CREATE TABLE queue_state (
    queue_id TEXT PRIMARY KEY,
    revision INTEGER NOT NULL DEFAULT 0,
    current_item_id TEXT,
    repeat_mode INTEGER NOT NULL,
    shuffle INTEGER NOT NULL CHECK (shuffle IN (0, 1)),
    volume REAL NOT NULL CHECK (volume >= 0.0 AND volume <= 1.0),
    muted INTEGER NOT NULL CHECK (muted IN (0, 1)),
    updated_at INTEGER NOT NULL,
    FOREIGN KEY (current_item_id) REFERENCES queue_items(item_id)
        ON DELETE SET NULL
);

CREATE TABLE queue_items (
    item_id TEXT PRIMARY KEY,
    queue_id TEXT NOT NULL REFERENCES queue_state(queue_id)
        ON DELETE CASCADE,
    track_id TEXT NOT NULL REFERENCES tracks(track_id)
        ON DELETE RESTRICT,
    selected_source_id TEXT REFERENCES track_sources(source_id)
        ON DELETE SET NULL,
    position INTEGER NOT NULL,
    position_ms INTEGER NOT NULL DEFAULT 0 CHECK (position_ms >= 0),
    origin INTEGER NOT NULL,
    unavailable INTEGER NOT NULL DEFAULT 0 CHECK (unavailable IN (0, 1)),
    last_error_json TEXT,
    added_at INTEGER NOT NULL,
    UNIQUE(queue_id, position)
);
~~~

当前 queue_state.current_item_id 与 queue_items 存在互相引用。初始迁移时先创建 queue_items，再创建带外键的 queue_state，或使用后置迁移添加约束。

### 4.2 账号和来源

内部 account_id 是 UUID，平台账号还需要单独保存 provider_account_key，用于识别同一平台账号。

~~~sql
CREATE UNIQUE INDEX accounts_provider_key_uq
ON accounts(provider_id, provider_account_key)
WHERE provider_account_key IS NOT NULL;

CREATE UNIQUE INDEX track_sources_public_uq
ON track_sources(provider_id, stable_id)
WHERE account_id IS NULL;

CREATE UNIQUE INDEX track_sources_private_uq
ON track_sources(provider_id, account_id, stable_id)
WHERE account_id IS NOT NULL;
~~~

SQLite 的普通 UNIQUE 允许 NULL 重复，因此来源唯一性必须使用这两个部分索引。

### 4.3 插件版本和存储

如果允许多个存储版本并存，主键必须包含 storage_version：

~~~sql
CREATE TABLE plugin_storage (
    plugin_id TEXT NOT NULL,
    storage_version TEXT NOT NULL,
    key TEXT NOT NULL,
    value_blob BLOB NOT NULL,
    value_size INTEGER NOT NULL,
    updated_at INTEGER NOT NULL,
    PRIMARY KEY (plugin_id, storage_version, key)
);
~~~

如果只允许一个当前存储版本，则应删除 storage_version，并把当前版本放入插件版本状态表。两种方案只能选择一种。

### 4.4 缓存索引

~~~sql
CREATE INDEX cache_entries_expiry_idx
ON cache_entries(partition, expires_at);

CREATE INDEX cache_entries_lru_idx
ON cache_entries(partition, last_accessed_at);

CREATE INDEX cache_entries_account_idx
ON cache_entries(provider_id, account_id, auth_epoch);

CREATE INDEX diagnostic_index_expiry_idx
ON diagnostic_index(expires_at);
~~~

文件写入顺序固定为：

~~~text
写入临时文件 → fsync → 原子 rename → SQLite 插入或更新索引
~~~

SQLite 提交失败时，后台清理任务删除孤儿文件。索引提交成功但文件缺失时，读取按 cache miss 处理并删除索引。

## 5. 类型、时间和 JSON

- 首版使用 UUID 文本，统一小写带连字符格式。数据库规模较小，暂时不需要改用 BLOB(16)。
- 数据库状态字段建议使用 INTEGER 加 CHECK 约束，C++ 枚举负责映射。
- 数据库时间统一使用 UTC Unix 毫秒。单调 deadline 只存在于内存。
- JSON 只保存平台扩展字段。标题、艺人、专辑、Provider、Account、稳定 ID、来源状态、协议、seek 能力、队列位置和缓存 TTL 都应使用独立列。

## 6. SQLite 参数和并发

~~~sql
PRAGMA foreign_keys = ON;
PRAGMA journal_mode = WAL;
PRAGMA synchronous = FULL;
PRAGMA busy_timeout = 3000;
PRAGMA temp_store = MEMORY;
PRAGMA trusted_schema = OFF;
PRAGMA wal_autocheckpoint = 1000;
PRAGMA journal_size_limit = 67108864;
~~~

写事务建议使用 BEGIN IMMEDIATE。SQLite 只允许一个写者，DatabaseService 单写入执行域应保持不变。

## 7. 迁移和备份

建议新增迁移表：

~~~sql
CREATE TABLE schema_migrations (
    version INTEGER PRIMARY KEY,
    name TEXT NOT NULL,
    checksum TEXT NOT NULL,
    applied_at INTEGER NOT NULL,
    app_version TEXT NOT NULL
);
~~~

启动时校验已应用迁移的 checksum、当前 schema version 和代码支持范围。未知未来版本进入只读兼容错误。

WAL 模式下禁止直接复制 toneferry.db 作为一致性备份。使用 SQLite Online Backup API，或先执行受控 checkpoint 再复制数据库文件。恢复到新文件后，先运行 quick_check、外键检查和最小读取测试，再替换活动文件。

## 8. 推荐索引

~~~sql
CREATE INDEX track_sources_track_idx
ON track_sources(track_id);

CREATE INDEX track_sources_provider_idx
ON track_sources(provider_id, availability);

CREATE INDEX queue_items_queue_position_idx
ON queue_items(queue_id, position);

CREATE INDEX favorites_updated_idx
ON favorites(updated_at DESC);

CREATE INDEX play_history_track_idx
ON play_history(track_id, started_at DESC);

CREATE INDEX local_assets_state_idx
ON local_assets(authorization_state, updated_at DESC);

CREATE INDEX plugin_versions_health_idx
ON plugin_versions(plugin_id, health_state);
~~~

每增加一个索引，都要用 EXPLAIN QUERY PLAN 验证查询收益，并评估写入成本。

## 9. 事务策略

- 队列插入、删除、移动、当前项变更、模式变更和当前位置保存使用事务。
- 账号状态、authEpoch、默认账号和 credentialRef 在数据库事务中更新。CredentialStore 不持有 SQLite 事务。
- 插件 staging、摘要校验、版本记录和 active/previous 切换使用可恢复顺序。
- 事务提交后发布 Core 事件。
- 事件只存在内存时，不需要 Event Outbox。引入跨进程或远程同步后再增加 Outbox。

## 10. 保留策略

| 数据 | 推荐保留策略 |
|---|---|
| 队列和收藏 | 用户主动删除 |
| 播放历史 | 默认 10,000 条，支持用户清空 |
| 搜索和详情缓存 | TTL + 容量 + LRU |
| 诊断索引 | 默认 30 天，用户主动导出 |
| 插件 previous 版本 | 至少保留一个可回滚版本 |
| 已失效来源候选 | 保留元数据，定期清理长期不可用项 |
| 本地资产记录 | 用户撤销授权前保留状态 |

## 11. DBA 实施顺序

1. 冻结 tracks、track_sources、queue_state、queue_items、accounts 的主键和外键。
2. 修正匿名来源唯一性、当前队列项外键和插件存储版本主键。
3. 建立 0001_initial.sql、schema_migrations 和 Entity 映射。
4. 建立队列事务、恢复和 revision 冲突测试。
5. 建立 SQLite Online Backup、恢复和损坏测试。
6. 建立缓存文件与索引的一致性清理任务。
7. 使用真实查询运行 EXPLAIN QUERY PLAN，再决定是否增加全文搜索或更多索引。

## 12. 结论

首版数据库继续使用 SQLite，把它定位为用户业务状态库和元数据索引库。音频、HTTP 正文、封面正文、临时播放引用和秘密资料分别放在受控文件缓存、内存和 CredentialStore。

编码前必须完成匿名来源唯一约束、队列当前项外键、插件存储版本主键、迁移表、在线备份 API 和缓存文件一致性协议。

