export module ToneFerry.Platform.QuickJS:StorageTypes;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::platform::quickjs
{

/**
 * en: Parent-owned authority from the verified load plan, never supplied by the worker.
 * zh_CN: 父进程从已验签加载计划取得的授权，不接受 Worker 指定。
 */
struct StorageScope
{
    core::domain::PluginId plugin_;
    std::string            version_;
    std::uint64_t          quotaBytes_{};
    std::uint32_t          maxKeys_{};
};

/** en: On Plugin, read one key from this signed scope before the deadline. Missing values are nullopt;
 * present values are owned UTF-8 JSON bytes. Borrowed arguments expire when the callback returns.
 * zh_CN: 在 Plugin 域按签名授权及截止时间读取一键；缺键返回 nullopt，有值返回自有 UTF-8 JSON 字节。借用参数仅本次回调有效。 */
using StorageHost = std::function<core::domain::Result<std::optional<std::vector<std::byte>>>(
    const StorageScope&, std::string_view, const core::domain::OperationContext&)>;

/** en: One ordered change: nullopt removes the key; otherwise the owned bytes contain one UTF-8 JSON value.
 * zh_CN: 单个有序变更；nullopt 删除键，否则自有字节包含一个 UTF-8 JSON 值。 */
struct StorageWrite
{
    std::string                           key_;
    std::optional<std::vector<std::byte>> value_;
};

/** en: On Plugin, apply the entire owned batch atomically under the signed scope and deadline. Borrowed arguments
 * expire on return. Enforce final occupancy in the transaction; return OutcomeUnknown for an unconfirmed commit.
 * zh_CN: 在 Plugin 域按签名范围和截止时间原子应用自有批次；借用参数在返回时失效。
 * 事务内检查最终占用；无法确认提交时返回 OutcomeUnknown。 */
using StorageWriter = std::function<core::domain::Result<void>(const StorageScope&, std::vector<StorageWrite>,
                                                               const core::domain::OperationContext&)>;

} /* namespace tone_ferry::platform::quickjs */
