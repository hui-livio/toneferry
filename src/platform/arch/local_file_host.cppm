export module ToneFerry.Platform.Arch.LocalFileHost;

import std;
import ToneFerry.Core.Plugin;
import ToneFerry.Core.Data;
import ToneFerry.Core.Domain;

export namespace tone_ferry::platform::arch
{

/** en: Synchronously check the native FLAC marker on an explicitly selected absolute regular file before
 * startup. Reject symlinks and unreadable paths. This grants no access and does not replace decoding.
 * zh_CN: 启动前同步检查用户明确选择的绝对路径普通文件的原生 FLAC 标记。拒绝符号链接和不可读路径。
 * 此检查不授予访问权限，也不替代解码。 */
[[nodiscard]] core::domain::Result<void> check_local_flac(const std::filesystem::path&          path,
                                                          const core::domain::OperationContext& context);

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
 * Set requireFlac for batch entries that will be queued before decoding. Check the marker on the authorization descriptor.
 * zh_CN: 通过回调持久化授权；缺少回调时抛出 std::invalid_argument。签发引用和开流时仍核验文件，读流不调用这些回调。
 * 对解码前就要入队的批次项设置 requireFlac，在授权使用的同一描述符上核验标记。 */
[[nodiscard]] std::unique_ptr<core::plugin::LocalMediaHost> make_local_file_host(LocalAssetStore store,
                                                                                 bool            requireFlac = false);

/** en: Maximum bytes per sealed local snapshot; larger files can only play without a durable offset.
 * zh_CN: 单个本地封印快照的字节上限；较大文件仍可播放，但不保存偏移。 */
inline constexpr std::uint64_t kLocalMediaSnapshotLimit{64 * 1024 * 1024};

/** en: Full-file version key and the read-only, seekable bytes used to compute it. The stream has one reader.
 * zh_CN: 整个文件的版本键及生成该键所用的只读、可定位字节流。流仅有一个读取方。 */
struct VersionedLocalMedia
{
    core::domain::MediaVersionId             version_;
    core::plugin::LocalMediaHost::ByteStream stream_;
};

/** en: On Plugin, consumes an already authorized local whole-file stream in the same opening context. Rewinds
 * and copies up to 64 MiB into a sealed, anonymous snapshot. Returns an owned stream at byte zero and its
 * deterministic version key. Does not authorize media; cancellation, deadline, incomplete input or an unavailable
 * snapshot returns an error. Cancellation cannot interrupt a read already blocked in the kernel.
 * zh_CN: 在 Plugin 域沿用开流上下文接管已授权的本地整文件流，回卷后复制最多 64 MiB 至封印的匿名快照。
 * 返回位于字节零的自有流及确定性版本键。不签发授权；取消、超时、输入不完整或无法创建快照时返回错误。
 * 取消不能中断已在内核中阻塞的读取。 */
[[nodiscard]] core::domain::Result<VersionedLocalMedia>
snapshot_local_media(core::plugin::LocalMediaHost::ByteStream source, const core::domain::OperationContext& context);

} /* namespace tone_ferry::platform::arch */
