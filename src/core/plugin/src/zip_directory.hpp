#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <string_view>
#include <vector>

namespace toneferry::core::plugin {

/// Checks the directory before libzip can allocate entries. Names borrow the input bytes.
std::expected<std::vector<std::string_view>, const char*> inspectZipDirectory(std::span<const std::byte> archive);

}  // namespace toneferry::core::plugin
