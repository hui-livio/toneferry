#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <string_view>
#include <vector>

namespace toneferry::core::plugin {

/**
 * @brief Preflights the ZIP central directory.
 * zh_CN: 在 libzip 为条目分配内存前检查中央目录；条目名借用输入字节。
 */
std::expected<std::vector<std::string_view>, const char*> inspectZipDirectory(std::span<const std::byte> archive);

}  // namespace toneferry::core::plugin
