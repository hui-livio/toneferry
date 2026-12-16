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

} /* namespace tone_ferry::ui::desktop */
