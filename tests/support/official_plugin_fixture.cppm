module;

#include <sodium.h>
#include <zip.h>

export module ToneFerry.Test.OfficialPluginFixture;

import std;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::test::official_plugin
{

namespace plugin = core::plugin;
using File       = std::pair<std::string, std::string>;
using Files      = std::vector<File>;
using Digest     = std::array<unsigned char, 32>;

inline constexpr std::string_view kManifest = R"({
  "manifestVersion": 1,
  "id": "toneferry.local-file",
  "version": "1.0.0",
  "displayName": "Local files",
  "mode": "local_only",
  "runtime": {"name":"quickjs-ng","version":"0.18.0"},
  "api": {"host":"1.0","provider":"1.0"},
  "entry":"index.js",
  "capabilities":["importLocal","playback"],
  "permissions":{"localMedia":true},
  "signer":{"keyId":"toneferry.test"}
})";

inline constexpr std::string_view kCanonicalManifest =
    R"({"api":{"host":"1.0","provider":"1.0"},"capabilities":["importLocal","playback"],)"
    R"("displayName":"Local files","entry":"index.js","id":"toneferry.local-file","manifestVersion":1,)"
    R"("mode":"local_only","permissions":{"localMedia":true},"runtime":{"name":"quickjs-ng","version":"0.18.0"},)"
    R"("signer":{"keyId":"toneferry.test"},"version":"1.0.0"})";

/**
 * @brief Creates a deterministic signing key for tests.
 * zh_CN: 用重复的种子字节派生测试密钥；不得作为生产签名密钥使用。
 */
struct FixtureKey
{
    explicit FixtureKey(unsigned char seedByte);
    ~FixtureKey();

    plugin::Ed25519PublicKey                              publicKey_{};
    std::array<unsigned char, crypto_sign_SECRETKEYBYTES> secretKey_{};
};

struct FixtureManifest
{
    std::string_view raw_       = kManifest;
    std::string_view canonical_ = kCanonicalManifest;
};

Digest sha256(std::string_view input);
std::string fixture_signing_message(Files payload, std::string_view raw, std::string_view canonical);
std::string signature_record(const FixtureKey& key, Files payload, std::string_view raw = kManifest,
                             std::string_view canonical = kCanonicalManifest);

/**
 * @brief Adds the Manifest and detached signature record to a test payload.
 * zh_CN: 使用测试密钥为内存中的载荷生成签名记录，并将 Manifest 与签名记录加入文件集合。
 */
Files sign_files(const FixtureKey& key, Files files, FixtureManifest fixture = {});
/** en: Signs test payloads with the additional local lyrics capability without changing legacy fixtures.
 * zh_CN: 为测试载荷附加本地歌词能力后签名，不改变旧测试包。 */
Files sign_lyrics_files(const FixtureKey& key, Files files);

Files signed_files(const FixtureKey& key, FixtureManifest fixture = {});

/**
 * @brief Builds an in-memory ZIP archive for a plugin test.
 * zh_CN: 按指定压缩方式写入文件；可通过回调调整条目，用于构造测试场景。
 */
std::vector<std::byte> archive_bytes(const Files& files, zip_int32_t compression = ZIP_CM_STORE,
                                     const std::function<void(zip_t*, zip_uint64_t)>& configureEntry = {});

} /* namespace tone_ferry::test::official_plugin */
