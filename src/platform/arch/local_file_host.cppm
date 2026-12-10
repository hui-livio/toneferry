export module ToneFerry.Platform.Arch.LocalFileHost;

import std;
import ToneFerry.Core.Plugin;
import ToneFerry.Core.Data;
import ToneFerry.Core.Domain;

export namespace tone_ferry::platform::arch
{

/** en: Opens explicitly selected absolute regular files; grants last only as long as the host instance.
 * Requires Linux openat2 and /proc/self/fd. Streams have one reader and may be cancelled from another thread.
 * zh_CN: 打开明确选中的绝对路径普通文件；授权仅在宿主实例存活期间有效。需要 Linux openat2 和 /proc/self/fd。
 * 流由单一读者读取，可从其他线程取消。 */
[[nodiscard]] std::unique_ptr<core::plugin::LocalMediaHost> make_local_file_host();

/** en: Callbacks synchronously dispatch each authorization operation to the Database domain.
 * The host owns all four required callbacks; their borrowed arguments expire on return.
 * zh_CN: 这些回调同步投递授权操作至 Database 域。宿主持有全部四个必需回调；回调的借用参数在返回时失效。
 */
struct LocalAssetStore
{
    std::function<core::domain::Result<void>(core::domain::LocalAssetId, const core::domain::ProviderId&,
                                             const core::data::LocalAssetSelection&,
                                             const core::domain::OperationContext&)>
        stage_;
    std::function<core::domain::Result<core::data::LocalAssetSelection>(
        core::domain::LocalAssetId, const core::domain::ProviderId&, const core::domain::OperationContext&)>
        load_;
    std::function<core::domain::Result<bool>(core::domain::LocalAssetId, const core::domain::ProviderId&,
                                             const core::domain::OperationContext&)>
        revoked_;
    std::function<core::domain::Result<void>(core::domain::LocalAssetId, const core::domain::ProviderId&,
                                             core::data::LocalAssetChange, const core::domain::OperationContext&)>
        change_;
};

/** en: Uses the supplied callbacks for durable grants. Missing callbacks throw std::invalid_argument.
 * File verification still occurs at reference issue and stream open; stream reads never use the callbacks.
 * zh_CN: 通过回调持久化授权；缺少回调时抛出 std::invalid_argument。签发引用和开流时仍核验文件，读流不调用这些回调。 */
[[nodiscard]] std::unique_ptr<core::plugin::LocalMediaHost> make_local_file_host(LocalAssetStore store);

} /* namespace tone_ferry::platform::arch */
