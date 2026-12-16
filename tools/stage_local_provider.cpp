#include <cstdlib>
#include <sodium.h>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.UI.Desktop.LocalProviderPackage;

int main(int argc, char** argv)
try
{
    namespace fs = std::filesystem;
    tone_ferry::core::plugin::Ed25519PublicKey key{};
    if (argc != 4 || std::string_view{argv[2]}.size() != 2 * key.size() ||
        sodium_hex2bin(key.data(), key.size(), argv[2], 2 * key.size(), nullptr, nullptr, nullptr) != 0)
        return EXIT_FAILURE;

    const auto package{tone_ferry::ui::desktop::read_signed_provider_archive(argv[1], key)};
    if (!package)
    {
        std::cerr << package.error().messageKey_ << '\n';
        return EXIT_FAILURE;
    }
    /* en: The verifier guarantees SemVer. Stage its exact input before publishing the relative selector.
     * zh_CN: 校验器已保证版本符合 SemVer。先暂存本次验签输入的原始字节，再创建相对版本链接。 */
    const fs::path stage{argv[3]};
    const auto     directory{stage / package->version_};
    fs::create_directories(directory);
    std::ofstream output;
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.open(directory / "local-provider.zip", std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(package->bytes_.data()),
                 static_cast<std::streamsize>(package->bytes_.size()));
    output.close();
    fs::create_symlink(package->version_, stage / "distributed");
    return EXIT_SUCCESS;
}
catch (...)
{
    std::cerr << "Could not stage the local provider\n";
    return EXIT_FAILURE;
}
