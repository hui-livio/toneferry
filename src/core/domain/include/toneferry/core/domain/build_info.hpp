#ifndef TONEFERRY_CORE_DOMAIN_BUILD_INFO_HPP
#define TONEFERRY_CORE_DOMAIN_BUILD_INFO_HPP

#include <string_view>

namespace toneferry::core::domain {

/// 返回项目名称；视图在整个进程生命周期内有效。
/// Returns the project name; the view remains valid for the lifetime of the process.
[[nodiscard]] std::string_view project_name() noexcept;
/// 返回配置时由 CMake 注入的版本，不读取运行时文件。
/// Returns the version supplied by CMake at configure time; does not read runtime files.
[[nodiscard]] std::string_view project_version() noexcept;

}  // namespace toneferry::core::domain

#endif  // TONEFERRY_CORE_DOMAIN_BUILD_INFO_HPP
