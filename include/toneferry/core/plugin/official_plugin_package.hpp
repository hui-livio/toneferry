#pragma once

#include "toneferry/core/plugin/provider_manifest.hpp"

#include <array>
#include <cstddef>
#include <map>
#include <memory>
#include <span>
#include <utility>

namespace toneferry::core::plugin {

using Ed25519PublicKey                                          = std::array<unsigned char, 32>;
using PluginPackageDigest                                       = std::array<unsigned char, 32>;
inline constexpr std::string_view officialLocalPluginId         = "toneferry.local-file";
inline constexpr std::size_t      officialPluginArchiveMaxBytes = 128ULL * 1024 * 1024;

/**
 * @brief Owns the verified plugin payload.
 * zh_CN: 运行时直接使用已经验签的载荷字节。
 */
class VerifiedOfficialPlugin {
public:
    [[nodiscard]] ProviderManifest manifest() const { return manifest_; }
    [[nodiscard]] PluginPackageDigest packageDigest() const noexcept { return digest_; }
    /**
     * @brief Shares the immutable bytes of a verified file.
     * zh_CN: 返回的字节共享不可变存储，包对象销毁后仍然有效。
     */
    [[nodiscard]] std::shared_ptr<const std::string> file(std::string_view path) const noexcept {
        if (!payload_) {
            return {};
        }
        const auto found = payload_->find(path);
        if (found == payload_->end()) {
            return {};
        }
        return {payload_, &found->second};
    }

private:
    friend domain::Result<VerifiedOfficialPlugin> verifyOfficialLocalPlugin(std::span<const std::byte>,
                                                                            const std::optional<Ed25519PublicKey>&);
    using Files = std::map<std::string, std::string, std::less<>>;
    VerifiedOfficialPlugin(ProviderManifest manifest, PluginPackageDigest digest, Files payload)
        : manifest_(std::move(manifest)), digest_(digest), payload_(std::make_shared<const Files>(std::move(payload))) {
    }

    ProviderManifest             manifest_;
    PluginPackageDigest          digest_;
    std::shared_ptr<const Files> payload_;
};

/**
 * @brief Verifies an official local plugin against the pinned key.
 * zh_CN: 公钥由可信宿主配置提供；未配置固定公钥时拒绝加载。
 */
[[nodiscard]] domain::Result<VerifiedOfficialPlugin>
verifyOfficialLocalPlugin(std::span<const std::byte> archive, const std::optional<Ed25519PublicKey>& officialKey);

}  // namespace toneferry::core::plugin
