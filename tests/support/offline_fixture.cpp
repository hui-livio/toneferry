#include <catch2/catch_test_macros.hpp>
#include <sodium.h>

import std;
import ToneFerry.Test.OfficialPluginFixture;

TEST_CASE("Stage a test-only local provider for isolated offline acceptance")
{
    namespace fixture = tone_ferry::test::official_plugin;
    namespace fs      = std::filesystem;

    /* en: Only the dedicated test build consumes this public key and ZIP. The test signing key
     * stays in memory and the production verifier still checks the staged archive.
     * zh_CN: 仅专用测试构建使用此公钥和 ZIP。测试签名密钥只驻留内存，
     * 暂存归档仍由生产验签工具检查。 */
    const fs::path directory{TONE_FERRY_FIXTURE_DIRECTORY};
    std::ifstream  source{TONE_FERRY_FIXTURE_SOURCE, std::ios::binary};
    REQUIRE(source);
    std::string script{std::istreambuf_iterator<char>{source}, {}};
    REQUIRE_FALSE(script.empty());
    const fixture::FixtureKey key{42};
    fixture::Files            payload{
        {"index.js", std::move(script)}
    };
    const auto    archive{fixture::archive_bytes(fixture::sign_search_files(key, std::move(payload)))};
    std::ofstream zip{directory / "test-provider.zip", std::ios::binary};
    zip.write(reinterpret_cast<const char*>(archive.data()), static_cast<std::streamsize>(archive.size()));
    zip.close();
    REQUIRE(zip);

    std::array<char, 2 * crypto_sign_PUBLICKEYBYTES + 1> hex{};
    sodium_bin2hex(hex.data(), hex.size(), key.publicKey_.data(), key.publicKey_.size());
    std::ofstream pin{directory / "test-public-key.hex"};
    pin << hex.data() << '\n';
    pin.close();
    REQUIRE(pin);
}
