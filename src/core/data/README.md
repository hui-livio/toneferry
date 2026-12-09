# 数据模块边界

`ToneFerry.Core.Data` 提供 Linux 上的 `DatabaseService`。调用方从 XDG 配置解析专用数据目录，在持有应用实例锁的 Database 执行域内打开、使用和释放服务。服务以 0700 创建数据目录，以 0600 创建 `toneferry.db`，并拒绝不符合所有权、类型或权限约定的现有目录和文件。

[`0001_initial.sql`](migrations/0001_initial.sql) 及其 SHA-256 摘要在构建时嵌入模块。首次打开空库时，表、索引和 `schema_migrations` 记录一起提交。重开时核对结构、版本和摘要。启动检查包括 SQLite 连接 PRAGMA、`quick_check` 和外键完整性。详细约定见 [12 数据契约](../../../docs/12-数据访问与持久化详细设计.md)。

启动和迁移使用 SQLite3 C API。字体比例 `appearance.fontScale` 是设置仓储的首个切片：通过 ormpp 类型化实体读取同一快照，写入前在事务内比较整个 settings 表的修订号，提交成功才向桌面返回新值。全栈桌面在持有 `instance.lock` 后启动 Database 执行域，关停时先关闭连接、最后释放锁。无持久化参数的测试会话不打开数据库。

多表投影的契约见[查询与映射约定](../../../docs/12-数据访问与持久化详细设计.md#orm-和-dto-约束)。固定本地队列已支持在同一事务内替换顺序与当前项，过期 revision 不覆盖已提交状态；它引用已有曲目，不签发文件授权。队列续播与迁移前一致性备份尚未接入。
