module ToneFerry.Core.Plugin:ZipDirectory;

import std;

namespace tone_ferry::core::plugin {

/**
 * @brief Preflights the ZIP central directory.
 * zh_CN: 在 libzip 为条目分配内存前检查中央目录；条目名借用输入字节。
 */
std::expected<std::vector<std::string_view>, const char*> inspect_zip_directory(std::span<const std::byte> archive);

} /* namespace tone_ferry::core::plugin */
