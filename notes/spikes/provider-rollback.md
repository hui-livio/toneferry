# TF-P004 · T12.3 本地音源版本切换预研

2026-12-21，基线 `7f05881`。供主控复审的方案与数据库原型，生产加载路径保持原状。

## D-004 供给条件

[桌面构建](../../src/ui/desktop/CMakeLists.txt)默认将 `TONEFERRY_LOCAL_PROVIDER_ARCHIVE` 和 `TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY` 留空，配置时须同时提供正式 ZIP 和 64 位十六进制公钥。当前工作树的跟踪文件中没有 ZIP、.pub 或 PKGBUILD。外部正式包、发布者及独立核对公钥的渠道均待主控确认。T12.1 正式安装与 T14 继续受阻。签名私钥不进入客户端。

## 建议的切换顺序

1. 在实例锁内，由 [LocalServices](../../src/platform/arch/detail/local_playback_services.cppm) 先读启停意图和绑定。现有 [启停写入](../../src/core/data/database_provider_storage.cpp) 允许只有绑定、版本槽为空。无活动版本时从只读安装包首次导入 A。必须在系统升级前保留 A 的已验签副本。若旧构建从未保留 A 且系统已覆盖它，明确报告无可回滚版本。
2. 在用户数据目录 `plugins/toneferry.local-file/versions/<version>/provider.zip` 保存不可变副本。验证官方预置公钥、已绑定公钥、ID、签名、权限和运行时兼容性。版本必须为安全单段，拒绝链接越界和同版不同摘要。先同盘暂存、同步文件和目录，再原子改名并同步父目录。只在明确升级时接受 B，回滚后重启不能因系统仍带 B 自动切回。
3. 串行化启停与切换。关闭入口，停止旧 Context，丢弃旧代回调。启用时隔离预检候选 Worker，禁止提前发布或写入活动存储。停用时只验包，不启动 Worker。Database 域短事务重核绑定与预期旧槽，登记版本、迁移及元数据，把旧 active 移到 previous 并切换 active，保留当下的 `plugins.state`。事务内不调用 JS。提交成功且仍启用才发布新会话。失败时释放候选，按已提交槽重新验签恢复。
4. 以 [数据库槽](../../docs/12-数据访问与持久化详细设计.md#插件事务) 为唯一选择依据。提交前中断仍选 A，提交后中断选 B。重启从库重建目录链接和 state.json，孤立目录不能自动激活。读取失败或选中包损坏时拒绝启动并诊断，禁止静默改读系统包。显式回滚时重验 previous 并交换两槽，保留各版存储。仅在确认无引用后清理多余版本。
5. 停用重启跳过 Worker，显式启用重读选中包并重新验签，沿用启用落库成功后才发布的约束。[存储访问](../../src/core/data/plugin_storage_rows.cppm) 仍要求活动版本、启用和 Trusted 同时成立。

## DB-06 原型复验

仓库根执行 `python3 notes/spikes/provider_rollback.py -v`。使用[生产初始迁移](../../src/core/data/migrations/0001_initial.sql)和独立临时 SQLite 库，四例通过。每次重开核对外键、版本记录、摘要、槽位和启停状态。

- 拒绝验签失败、不同公钥、同版不同摘要，A 不变。
- B 已提交后，拒绝仍以 A 为预期活动版本的 C 请求，不写入 C。
- 停用后升级到 B，重复请求不覆盖 previous，回滚至 A 后仍停用。
- 子进程在提交前、提交后分别直接退出，父进程重开分别看到 A／空、B／A。

首轮夹具插入与切换嵌套事务导致失败，分开提交后复测通过。原型使用固定验签结果与模拟元数据。T12.3 仍需真实签名 A/B、文件落盘故障、Worker 失败、存储迁移与安装版重启验证。现有 create_provider 每次重读安装包，接入时必须将加载来源改成经复核的活动槽。

## 第二轮 · 签名文件槽与进程退出

基线 `2ef9a0a`。复用已有 Clang Debug 离线构建目录的模块、测试库和生产暂存工具，需已构建 `toneferry_offline_fixture` 和 `toneferry_stage_local_provider`。在仓库根执行 `sh notes/spikes/check_provider_slots.sh build/ci-offline`。本轮三例通过，原数据库四例复测通过。

- [签名夹具](provider_slot_fixture.cpp)用仓库测试密钥签出 1.0.0 和 2.0.0。[文件槽探针](provider_slots.py)让生产工具验证包并从 distributed 读取版本。重写 B 的 JS 并保留原签名，即使 ZIP 可读也无法发布，重新打开数据库、核对摘要并重验 A 成功。
- 同一临时文件系统中，子进程依次在暂存同步后、目录改名并同步后、数据库提交前和提交后退出。前三次只选 A，最后一次选择 B，再从保留的 A 回滚。每次均由父进程从库定位并重新验包。探针用整个 ZIP 的 SHA-256 核对文件字节，不定义正式签名消息的摘要格式。
- B 落盘后注入预检拒绝，数据库仍选 A。这里只模拟拒绝信号，未启动 Worker，未验证 JS 初始化、旧会话重建、掉电、并发写入或生产目录安全。夹具公钥仅用于测试，D-004 仍待正式供给。

## 第三轮 · QuickJS Worker 预检与失败恢复

基线 `cd971d6`，第二轮命令沿用，另需同一 Clang Debug 构建目录中的 `toneferry_quickjs_tests` 模块映射、适配器库和 `toneferry_quickjs_startup_worker`。三项文件槽测试及四项数据库测试复验通过。

- 签名有效的 B 另有一份初始化异步抛错的夹具，单独使用临时目录。断言包已经落盘，失败来自[会话探针](provider_slot_worker.cpp)，错误键为 `plugin.runtime_initialize_failed`。篡改 JS 的无效包则在暂存工具验签时被拒，未发布 B。
- 预检使用真实 `LocalProviderSession::start`，成功后必须完成 `shutdown` 才允许进入切换事务。重开数据库时按活动槽定位文件，检查摘要和版本、重新验签并再启停 Worker。初始化失败及提交前中断恢复 A，提交后中断恢复 B，显式回滚后恢复 A。
- 这里只验证独立会话的启动和关闭。脚本使用最小 JS 能力夹具，不接入桌面播放或插件存储，不覆盖在用会话交接。未提交的 B 目录不会被选中，生产接入仍需处理孤立目录清理和停用状态下跳过预检。

## 第四轮 · 生产数据层双槽事务

[DatabaseService](../../src/core/data/data.cppm) 新增 load_plugin_slots 和 switch_plugin_version。宿主须先完成公钥绑定、包验签与同盘落盘，持实例锁在 Database 域提交。事务重读公钥和完整双槽快照，拒绝旧快照及同版内容冲突，更新后复核两个槽。丢失提交回执后先重读快照，不将旧请求视作新授权。事务不修改启停意图，亦不启动 Worker。

在 Release 构建运行 `build/release/toneferry_tests '[slots]'`。覆盖未绑定、错误公钥、路径越界、停用升级、重启与回滚、存储隔离、旧快照和触发器忽略写入。另运行第二轮命令验证测试签名文件槽。新增停用用例禁止预检，在升级、重启、回滚时仍验包，恢复启用后再启停 Worker。

文件和 Worker 测试仍用独立夹具。桌面加载源未切换到版本槽，尚需串行化在用会话交接、存储迁移和失败恢复。新接口不承担 ZIP 真实性验证。

## 第七批 · 在用 A 与候选初始化失败

基线 `ed5fc07`，复用主工作树的 Clang Debug 离线构建。运行第二轮脚本，签名文件槽 5 项通过，另跑 DB-06 原型 4 项通过。

新增 `test_live_session_survives_failed_candidate`。A 的测试包声明歌词能力，探针在同一 LocalProviderSession 内先完成一次 get_lyrics，等待独立进程预检 B。确认 B 已通过验签且返回 `plugin.runtime_initialize_failed` 后，通知 A 再调用一次。两次均须收到有效回执且各触发一次 Host 读取，随后正常关停 A。重开数据库核对 A／空并重新验签启动。

这验证了隔离预检失败时保留旧会话的可行性。生产接入仍需在 Plugin 域串行化切换，冻结新请求并等当前调用返回。预检失败时核对绑定、启停和双槽仍一致才恢复旧入口，成功时待事务提交后再发布新会话并隔离旧回调。本例的两个探针分属不同宿主进程，未覆盖同宿主交接、实际播放、存储迁移和成功切换后的在用回滚。

## 第九批第四轮 · B6 生产接入与复验

2026-12-22，基线 `dev@6fde960`。本节取代前述探针的生产接入待办。桌面在实例锁内执行[离线切换](../../src/ui/desktop/services/local_provider_package.cpp)，以[已提交双槽](../../docs/12-数据访问与持久化详细设计.md#插件事务)交接会话。正常启动只在缺活动槽时读取发行包。旧包的 API 为 1.0/1.0，搜索包为 1.1/1.1。两者均不申请私有存储，沿用同一份宿主库和授权记录。没有迁移表或修改已发布的迁移脚本。

### 复验入口

在启用桌面、QuickJS、测试签名包及 `TONEFERRY_BUILD_TESTS=ON` 的 Clang Debug 离线构建中执行。

```sh
cmake --build build/round28-offline --target toneferry_desktop toneferry_tests -j5
build/round28-offline/toneferry_tests '[slots],[provider],[plugin-storage],[activation]' --reporter compact
ctest --test-dir build/round28-offline --output-on-failure --no-tests=error \
  -R 'toneferry.desktop.installed_(runtime|provider_missing|provider_invalid_signature)$|toneferry.local_media.distribution$'
```

本次构建通过，Catch2 10 项共 1172 个断言通过，安装与独立打包 CTest 4 项通过。按下表区分已验证的失败点。

| 入口 | 触发与结果 |
|---|---|
| [DatabaseService](../../tests/component/database_service.cpp) | 首装时在版本插入前中止事务，公钥、启停与版本记录均未提交。删除故障触发器后首装成功。停用后重放首装请求被拒，启停意图不变。保留旧版仅含启停记录及版本间存储隔离断言 |
| [真实签名和 Worker](../../tests/e2e/local_provider_package.cpp) | 以测试签名生成 A 1.0.0 和 B 1.1.0。篡改载荷、初始化抛错、版本目录链接均拒绝升级。预置冲突版本记录让 B 落盘后事务失败，重开仍加载 A。移除冲突后重试成功，幂等重装保留上一槽。回滚后系统仍提供 B，重开仍加载 A |
| 同一测试的停用与重验分支 | 停用后移除 Worker 可执行文件，升级、重开和回滚均未启动 Worker，数据库仍为停用。加载回调重新读取同版不同签名内容或符号链接时拒载，无发行包降级路径 |

首次试验在打开数据库前加入触发器，旧库结构校验即拒绝，未到达切换事务。后改为注入同版本不同摘要的记录，另在已打开的组件连接中测试首装事务中止。

在临时安装目录另用测试签名包执行 `toneferry --upgrade-local-provider`，从 1.0.0 升至 1.1.0，再以 `toneferry --rollback-local-provider` 退回 1.0.0。重启后槽顺序为 1.0.0／1.1.0。桌面占锁时维护返回 `instanceLock.busy`，退出后升级成功。该次禁用实际音频输出，宿主返回 `AudioDeviceUnavailable`，仅用于验证启动选槽和锁冲突。

**复验范围。** 当前支持退出桌面后维护。运行中热切换、断电恢复和第三方插件跨版私有数据迁移仍待独立验证。正式签名仍依赖 D-004。

**P2 后续跟踪。** 升级超过两个版本或暂存时异常退出可能累积无引用目录和临时文件。后续在实例锁内核对双槽、版本记录及恢复依赖，增加只清理已确认无引用文件的测试。当前重启不扫描或自动激活这些文件。

## 第九批第五轮 · B6 中断回收与备份恢复

2026-12-22，基线 `dev@7b4454e`。[暂存实现](../../src/ui/desktop/services/local_provider_package.cpp)在已持有的私有版本目录下优先使用 Linux 匿名临时文件。写完并同步后才用 `linkat(AT_EMPTY_PATH)` 创建正式文件名。写入中断时最后一个描述符关闭，内核回收未发布的文件。文件系统不支持匿名创建或按描述符发布时，仍可独占创建随机具名临时文件并用 `RENAME_NOREPLACE` 发布。两者均须同步目录、重验包身份再提交双槽，写入、同步或空间不足的错误直接返回。

回退路径仅在本次调用持有文件描述符时清理。实例锁和私有目录限制并行写入，清理前以 `AT_SYMLINK_NOFOLLOW` 核对设备号、inode、普通文件类型和唯一链接。改名成功立即解除清理。没有按文件名前缀扫描，也没有递归删除目录。该策略以实例锁约束参与维护的进程，不防御绕开锁且持续替换目录项的同用户进程。

### 中断与恢复回归

[组件用例](../../tests/e2e/local_provider_package.cpp)在隔离临时目录使用测试签名包，停用状态下仅限制测试子进程的单文件大小。写入约 256 KiB 的候选时在 128 KiB 触发 `SIGXFSZ`，子进程立即退出，跳过析构。旧实现在版本目录留下第四个文件，原断言失败。修复后在支持匿名文件的测试目录仅保留预置的三个同名模式条目，包括普通文件、符号链接和指向恢复包的硬链接。未发布 `provider.zip`，重开仍加载 A，重试升级和回滚成功，恢复包及链接均未受影响。已有用例继续验证发布后、数据库提交前失败时重试可复用已验签文件。幂等重装后目录只含正式文件。

第二个用例在 A 1.0.0 时创建 SQLite 备份，再升至 B 1.1.0 和 C 1.1.1。确认双槽为 C／B 后，在同一临时目录另存当前库，选用校验恢复出的 A 库。重启成功读取 A，B、C 均完整保留。

### 执行记录

Clang Debug，`TONEFERRY_BUILD_TESTS=ON`。首次构建 Clang 在并行修改的桌面测试文件上异常退出。重试时提高本次构建进程栈上限，未改工具链配置。最终构建成功。

```sh
ulimit -s 65536
cmake --build build/round28-offline --target toneferry_tests -j4
build/round28-offline/toneferry_tests '[slots],[provider],[activation],[plugin-storage],[backup]' --reporter compact
ctest --test-dir build/round28-offline --output-on-failure --no-tests=error \
  -R 'toneferry.desktop.installed_(provider_slots|provider_invalid_signature|provider_missing|runtime)$'
```

Catch2 18 项 1599 个断言通过，安装版 CTest 4 项通过。另在临时目录复用测试目标的对象，用链接器 `--wrap=linkat` 模拟发布返回 `EOPNOTSUPP`。具名回退验证 `[slots],[provider]` 6 项 1077 个断言通过。未在真实缺少匿名文件能力的文件系统或断电条件下验证。

### P2 历史文件回收边界

匿名暂存写中断的残留问题已解决。旧版和具名回退在异常退出后可能遗留文件。单靠名称、属主、权限、年龄或是否在当前双槽内均无法判定可删。现阶段保留这些文件和历史版本目录。后续回收前须能证明以下条件。

- 文件确由本应用创建、身份仍一致、无其他链接或在用句柄，并有持锁状态下可复核的发布和清理记录。
- 当前槽、上一槽、`plugin_versions`、版本化存储、未完成的迁移和切换均不再引用该版本。
- 已核对保留的数据库备份、待恢复副本、回滚包和外部备份策略。恢复所需的版本仍有可用、可重新验签的独立副本。无法核实其中任一项时保留原件。

## 第九批第六轮 · B6 历史版本依赖核验

2026-12-22，基线 `dev@0dbadf6`。P2 继续跟踪。即使只有一个用户、没有其他进程、双槽已换成 C／B，A 仍有三处依赖。

在 SQLite 内存库启用外键，执行[初始迁移](../../src/core/data/migrations/0001_initial.sql)，创建测试插件 p，逐次执行[切槽事务](../../src/core/data/database_provider_storage.cpp)中的版本插入和双槽更新 SQL。装入 A（1.0.0）后写入一条 A 专属存储记录，用 SQLite backup 复制到另一内存库，再向原库依次写入 B（1.1.0）、C（1.1.1）。使用占位摘要和密钥字段，仅验证 SQL。两库的 `PRAGMA foreign_key_check` 均返回零行。

| 核对对象 | 当前库 | A 时点备份 |
|---|---|---|
| 活动槽／上一槽 | C／B | A／空 |
| `plugin_versions` 登记 | A、B、C | A |
| 按插件和版本关联的 `plugin_storage` 条数 | A 有 1 条，B、C 各 0 条 | A 有 1 条 |

[存储查询](../../src/core/data/plugin_storage_rows.cppm)按活动版本关联数据。历史记录在 C 下不可见，切回 A 时仍需读取。[启动加载器](../../src/ui/desktop/services/local_provider_package.cpp)按恢复库的活动版本读取并重验归档，数据库备份本身不含归档。回收预演应分别报告版本登记、版本化存储和备份槽位这三处引用。任一命中均保留 A。即使三项均未命中，仍须逐项满足上节的身份、迁移及外部恢复条件。未执行清扫。

另用本目录已有的 `build/data/toneferry_tests` 运行 `[backup]`（7 例 166 条断言）和 `[slots]`（2 例 119 条断言），均通过。该二进制早于本轮基线，仅作数据层旁证。当前源码的签名包恢复仍由集成构建执行上节的三版本用例。
