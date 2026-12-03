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

/// Owns the verified payload bytes. The runtime consumes these bytes directly.
class VerifiedOfficialPlugin {
public:
    [[nodiscard]] ProviderManifest manifest() const { return manifest_; }
    [[nodiscard]] PluginPackageDigest packageDigest() const noexcept { return digest_; }
    /// Shares immutable bytes and remains valid independently of the package.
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

/// The key is supplied by trusted host configuration. An absent pin denies loading.
[[nodiscard]] domain::Result<VerifiedOfficialPlugin>
verifyOfficialLocalPlugin(std::span<const std::byte> archive, const std::optional<Ed25519PublicKey>& officialKey);

}  // namespace toneferry::core::plugin
