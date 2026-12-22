export module ToneFerry.Core.Plugin:OfficialPluginPackage;

import std;
import :ProviderManifest;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::plugin
{

using Ed25519PublicKey                                           = std::array<unsigned char, 32>;
using PluginPackageDigest                                        = std::array<unsigned char, 32>;
inline constexpr std::string_view kOfficialLocalPluginId         = "toneferry.local-file";
inline constexpr std::size_t      kOfficialPluginArchiveMaxBytes = 128ULL * 1024 * 1024;

/**
 * @brief Owns the verified plugin payload.
 * zh_CN: 运行时直接使用已经验签的载荷字节。
 */
class VerifiedOfficialPlugin
{
public:
    [[nodiscard]] ProviderManifest manifest() const
    {
        return manifest_;
    }

    [[nodiscard]] PluginPackageDigest package_digest() const noexcept
    {
        return digest_;
    }

    /** en: Borrow the exact signed Manifest bytes for the lifetime of this unmoved package.
     * zh_CN: 借用签名覆盖的清单原文，有效期至包移动或销毁。 */
    [[nodiscard]] std::string_view manifest_json() const noexcept
    {
        return manifestJson_;
    }

    /** en: Borrow the verified signer's SHA-256 fingerprint until this package moves or is destroyed.
     * zh_CN: 借用已核验签名者的 SHA-256 指纹，有效期至包移动或销毁。 */
    [[nodiscard]] std::string_view signer_fingerprint() const noexcept
    {
        return signerFingerprint_;
    }

    /**
     * @brief Shares the immutable bytes of a verified file.
     * zh_CN: 返回的字节共享不可变存储，包对象销毁后仍然有效。
     */
    [[nodiscard]] std::shared_ptr<const std::string> file(std::string_view path) const noexcept
    {
        if (!payload_)
        {
            return {};
        }
        const auto found = payload_->find(path);
        if (found == payload_->end())
        {
            return {};
        }
        return {payload_, &found->second};
    }

private:
    friend domain::Result<VerifiedOfficialPlugin> verify_official_local_plugin(std::span<const std::byte>,
                                                                               const std::optional<Ed25519PublicKey>&);
    using Files = std::map<std::string, std::string, std::less<>>;

    VerifiedOfficialPlugin(ProviderManifest manifest, PluginPackageDigest digest, Files payload,
                           std::string manifestJson, std::string signerFingerprint)
        : manifest_(std::move(manifest)), digest_(digest), payload_(std::make_shared<const Files>(std::move(payload))),
          manifestJson_{std::move(manifestJson)}, signerFingerprint_{std::move(signerFingerprint)}
    {
    }

    ProviderManifest             manifest_;
    PluginPackageDigest          digest_;
    std::shared_ptr<const Files> payload_;
    std::string                  manifestJson_;
    std::string                  signerFingerprint_;
};

/**
 * @brief Verifies an official local plugin against the pinned key.
 * zh_CN: 公钥由可信宿主配置提供；未配置固定公钥时拒绝加载。
 */
[[nodiscard]] domain::Result<VerifiedOfficialPlugin>
verify_official_local_plugin(std::span<const std::byte> archive, const std::optional<Ed25519PublicKey>& officialKey);

} /* namespace tone_ferry::core::plugin */
