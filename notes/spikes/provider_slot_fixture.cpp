#include <catch2/catch_test_macros.hpp>
#include <cstdlib>
#include <sodium.h>

import std;
import ToneFerry.Test.OfficialPluginFixture;

TEST_CASE("Sign two test versions")
{
    namespace fixture = tone_ferry::test::official_plugin;
    const auto* outputDir{std::getenv("SLOT_FIXTURES")};
    REQUIRE(outputDir);
    const std::filesystem::path                          destination{outputDir};
    const fixture::FixtureKey                            key{42};
    std::array<char, 2 * crypto_sign_PUBLICKEYBYTES + 1> hex{};
    sodium_bin2hex(hex.data(), hex.size(), key.publicKey_.data(), key.publicKey_.size());
    std::ofstream{destination / "pin"} << hex.data() << '\n';

    /* en: Update both signed representations, keeping the API versions unchanged.
     * zh_CN: 同步修改原文和规范化签名输入，保留 API 版本。 */
    for (const std::string name : {"1.0.0", "2.0.0", "broken"})
    {
        const std::string version{name == "broken" ? "2.0.0" : name};
        std::string       raw{fixture::kManifest};
        std::string       canonical{fixture::kCanonicalManifest};
        raw.replace(raw.find("1.0.0"), 5, version);
        canonical.replace(canonical.find("1.0.0"), 5, version);
        const std::string script{
            name == "broken" ? "export default { async initialize() { await 0; throw Error(); }, "
                               "importLocal() {}, resolvePlayback() {} };"
                             : "export default { initialize() {}, importLocal() {}, resolvePlayback() {}, "
                               "async getLyrics(ctx, {assetRef}) { return ctx.localMedia.getLyrics(assetRef); } };"};
        fixture::Files payload{
            {"index.js", script}
        };
        const fixture::FixtureManifest manifest{raw, canonical};
        const auto    archive{fixture::archive_bytes(name == "1.0.0"
                                                         ? fixture::sign_lyrics_files(key, std::move(payload))
                                                         : fixture::sign_files(key, std::move(payload), manifest))};
        std::ofstream output{destination / (name + ".zip"), std::ios::binary};
        output.write(reinterpret_cast<const char*>(archive.data()), static_cast<std::streamsize>(archive.size()));
        output.close();
        REQUIRE(output);
    }
}
