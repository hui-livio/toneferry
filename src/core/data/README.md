# 数据模块边界

`ToneFerry.Core.Data` 提供 Linux 上的 `DatabaseService`。调用方从 XDG 配置解析专用数据目录，在持有应用实例锁的 Database 执行域内打开、使用和释放服务。服务以 0700 创建数据目录，以 0600 创建 `toneferry.db`，并拒绝不符合所有权、类型或权限约定的现有目录和文件。

[`0001_initial.sql`](migrations/0001_initial.sql) 及其 SHA-256 摘要在构建时嵌入模块。首次打开空库时，表、索引和 `schema_migrations` 记录一起提交。重开时核对结构、版本和摘要。启动检查包括 SQLite 连接 PRAGMA、`quick_check` 和外键完整性。详细约定见 [12 数据契约](../../../docs/12-数据访问与持久化详细设计.md)。

此阶段的服务通过 SQLite3 C API 执行启动和迁移。ormpp Repository 接入尚未实现；目标是简单单表查询使用实体映射，复杂多表查询使用 `query_s`，见[查询与映射约定](../../../docs/12-数据访问与持久化详细设计.md#orm-和-dto-约束)。桌面组合根接入、续播恢复和 `ctx.storage` 由后续切片交付。已有库若需升级，须先实现已验证的一致性备份流程。
