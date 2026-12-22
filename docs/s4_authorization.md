# S4-B2 · TF-P003 本地授权查询交接

2026-12-22，第三轮。生产数据层已实现 [search_local_sources](../src/core/data/database_local_search.cpp)。[D-040](10-设计决策与缺口清单.md#本地音源契约) 的 JS 搜索接口仍为提案，B3 接入 Worker 与选播。

## 现有数据可以支撑首版查询

[初始表](../src/core/data/migrations/0001_initial.sql)已有公开来源唯一键 `(provider_id, stable_id) WHERE account_id IS NULL`。[入队事务](../src/core/data/database_queue.cpp)将资产 UUID 文本写入 `stable_id`，优先保存标题标签，缺失时取授权显示名。收藏重选可能给同一曲目追加来源。因此以来源为单位分页，保留原来源选播，曲目合并交给 Music 域。队列删除、重复入队和收藏状态均不决定授权。

B2 先复用下列候选集合。Host 从已校验调用上下文绑定官方 Provider，拒绝 JS 指定所有者。仅有活动资产但未提交曲目来源的记录不进入结果。

```sql
SELECT s.stable_id, t.track_id, t.title, t.album_title, a.display_name
FROM track_sources AS s
JOIN tracks AS t ON t.track_id = s.track_id
JOIN local_assets AS a ON a.asset_id = s.stable_id AND a.provider_id = s.provider_id
WHERE s.provider_id = :owner AND s.account_id IS NULL
  AND a.authorization_state = 'active'
  AND s.stable_id > :after
ORDER BY s.stable_id
LIMIT :fetch;
```

此处只验证授权候选。首屏将 `:after` 绑定为空串，续页绑定上页最后展示的稳定 ID，`:fetch` 为页长加一。多读的一项只判断是否还有下一页。[生产查询](../src/core/data/local_library_rows.cppm)在分页之前以 SQLite 的 instr 做区分大小写的字面匹配，百分号与下划线没有通配含义。

在 Database 域按 `track_id` 和 `artist_index` 读取有序艺术家，避免多位艺术家占用多行分页。标题缺失时取宿主校验过的文件名，禁止回传路径。首曲、批量后续曲目和追加项均通过[受控流](../src/core/plugin/src/local_media_host.cpp)读取 FLAC 标签，提交前复查授权，曲目、艺术家、来源和队列同事务写入。每个标签最多 1024 字节，跳过非法 UTF-8、控制字符和过长字段。FFmpeg 将多位艺术家合成分号分隔的字符串，按顺序最多保存 32 位。名称本身的分号也会被拆分。旧记录不回填，收藏重选保留原曲目标注。只复用原表和来源索引，未增加全文索引。

## B2 → B3 接口提案

- [通用校验](../src/core/plugin/src/provider_manifest.cpp)的 `requires_network_permission` 已豁免 `LocalOnly`。解读 [06](06-JS音源插件与扩展设计.md#本地文件-provider) 的 search 网络权限表时需区分本地模式。官方 Host/Provider API 1.0 包只接受必需的 `importLocal`、`playback` 和可选的 `lyrics`，不声明搜索。建议新增查询时单列 1.1/1.1 配对，旧宿主拒绝新包，新宿主显式保留 1.0/1.0 分支，混配拒绝。版本号待主控确认。
- 输入提示留在宿主。用户提交后，Music 域经 Worker 调用 `search(ctx, {query, limit, continuation?})`，JS 转发到拟议的 `ctx.localMedia.query`。仅对已启用且经官方信任校验、声明搜索和本地媒体权限的本地源开放。Database 域独占连接，短读事务结束后按值交付，禁止持事务等待 JS。
- 建议非空关键词按标题、艺术家或专辑作字面子串匹配，页长 1～100。先过滤授权与关键词，再按稳定 ID 升序从上一页末尾之后读取至多 `limit + 1` 项。返回 `{ok:true,value:{items,continuation?}}`，末页省略游标，无命中成功返回空数组。每项仅有 `stableId`、`title`、`artists`、可选 `album`。宿主核对 JS 回传来源与本页一致。禁止返回内部曲目键、文件身份、歌词、路径和播放引用。
- 游标为宿主保存的不透明句柄，绑定 Provider、操作、关键词、页长和末项。每页重查活动授权，新增且排在游标前的项下次搜索显示。跨请求、重启后、过期或非法游标及非法参数返回 `InvalidArgument`。停用或撤权时丢弃相关缓存，终态释放游标。
- 继承调用方 `OperationContext` 的截止时间，入队前、读取中和交付前检查。取消、超时、无权限和存储失败分别返回 `Cancelled`、`DeadlineExceeded`、`Forbidden`、`StorageFailure`，沿用 Host 错误封装。Music 按 [04](04-系统架构与接口设计.md) 的 `operation + subject` 和递增 revision 接收页面，取消或换代后仅结清原调用，迟到页不得更新界面或队列。

## 撤权与验证

[持久化层](../src/core/data/database_provider_storage.cpp)提交 `revoked_pending` 即停止访问，后续清理写入 `revoked`。选播按原 Provider 和稳定 ID 重查来源及授权，重新签发本次调用的临时引用。[平台开流](../src/platform/arch/src/local_file_host.cpp)再核对活动状态与文件身份。文件丢失或替换时提示重新选择，禁止改用同名文件。重新授权产生新 ID，旧结果继续失效。

| 触发与操作 | 预期与证据 |
|---|---|
| 用同名资产建库，0、7 同曲目且均有效，1～3 非活动，4、6 归属不一致，5 无来源，8 仅属另一 Provider，9 为账号私有来源 | 官方源只返回 0、7，另一 Provider 只返回 8。页长为一时依次得到 0、7、空 |
| 首屏后将 7 改为待清理并提交，续查，再分别在清理前后重开数据库 | 续查为空，两次重新查询都只返回 0 |
| 暂存、待清理或完成撤权后重启，尝试重签引用，再选择原文件 | [已有断言](../tests/component/database_service.cpp)要求重签返回 Forbidden，再选择生成不同 ID。本次仅审阅断言 |
| 同名两项、多人艺术家、空标题，移除队列后重启并翻页 | [数据库回归](../tests/component/database_local_search.cpp)通过。保留活动来源，每来源一项，艺术家有序，标题回退文件名 |
| 阻塞旧查询后取消并提交新词，再释放旧页；另测截止时间到期及复用旧游标 | B3 待测。旧操作仅结清一次，新列表保持不变，分别核对取消、超时和参数错误 |
| 查询后撤权再选播，另在解析后开流前撤权 | B3 待测。两次均不得取得字节流，可重新选择。按 [07](07-测试与验收文档.md#本地音源交付检查点) 留存 Worker 与宿主证据 |

### B2 设计验证入口

在仓库根目录运行 `python3 tests/architecture/test_authorized_local_sources.py -v`。[测试](../tests/architecture/test_authorized_local_sources.py)直接执行上方 SQL，在临时文件中应用初始迁移、启用外键，覆盖表中前两行。关闭连接再重开验证数据持久性，每次重开从首页查询。此探针只覆盖候选 SQL，已注册为 CTest 的 `toneferry.local_media.authorized_sources`。另由 C++ 组件测试覆盖真实入队与查询，包含跨页撤权、取消、超时及非法元数据整批拒绝。外部游标生命周期、Worker 和结果选播待 B3。
