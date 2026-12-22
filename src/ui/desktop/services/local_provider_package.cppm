export module ToneFerry.UI.Desktop.LocalProviderPackage;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::ui::desktop
{

/** en: Owns the signed archive and the version authenticated by its Manifest. No JS has run.
 * zh_CN: 拥有签名归档与已认证的 Manifest 版本，此时尚未执行 JS。 */
struct LocalProviderArchive
{
    std::vector<std::byte> bytes_;
    std::string            version_;
};

/** en: Read a regular file synchronously for packaging. Reject missing keys, oversized files and invalid
 * or incompatible archives without exposing paths. Only the returned bytes are suitable for staging.
 * zh_CN: 为打包同步读取普通文件。拒绝缺失公钥、超限、无效或不兼容的包，错误不含路径。仅返回的字节可用于暂存。 */
[[nodiscard]] core::domain::Result<LocalProviderArchive>
read_signed_provider_archive(const std::filesystem::path&                         file,
                             const std::optional<core::plugin::Ed25519PublicKey>& publicKey);

/** en: At startup, resolve only the distributed version relative to the absolute executable directory.
 * Return owned bytes or a path-free error. The Worker must still verify before creating a JS context.
 * zh_CN: 启动时仅相对可执行文件所在的绝对目录定位发行版本。返回自有字节或不含路径的错误。
 * Worker 创建 JS 上下文前仍须验签。 */
[[nodiscard]] core::domain::Result<std::vector<std::byte>>
read_local_provider_package(const std::filesystem::path&                         executableDirectory,
                            const std::optional<core::plugin::Ed25519PublicKey>& publicKey);

/** en: Startup keeps the committed slot. Only explicit maintenance changes an existing selection.
 * zh_CN: 启动沿用已提交的版本槽。仅显式维护操作可以改变已有选择。 */
enum class ProviderMaintenance
{
    Startup,
    Upgrade,
    Rollback
};

/** en: Owned callback for the Plugin lane. Reverify the selected bytes on every call under the instance lock.
 * zh_CN: 供 Plugin 域持有的回调。持实例锁期间每次调用均重新验签所选版本。 */
using LocalProviderLoader = std::function<core::domain::Result<std::vector<std::byte>>()>;

/** en: Before opening the desktop session, run on one exclusive maintenance thread under the instance lock.
 * Borrow absolute application and data directories and the pinned key. Import the distribution on first use,
 * or explicitly switch to the distribution or previous slot. Preflight enabled candidates in an isolated Worker.
 * Return an owned loader bound to the committed version. On failure do not fall back to another package.
 * zh_CN: 在桌面会话打开前持实例锁，在独占维护线程执行。借用绝对程序目录、数据目录与预置公钥。
 * 首次使用时导入发行包，显式请求时切换至发行包或上一槽。启用状态下用独立 Worker 预检候选。
 * 返回绑定已提交版本的自有加载回调，失败时禁止改读其他包。 */
[[nodiscard]] core::domain::Result<LocalProviderLoader>
select_local_provider(const std::filesystem::path& executableDirectory, const std::filesystem::path& dataDirectory,
                      const std::optional<core::plugin::Ed25519PublicKey>& publicKey, ProviderMaintenance action);

} /* namespace tone_ferry::ui::desktop */
