#ifndef TONEFERRY_CORE_DOMAIN_BUILD_INFO_HPP
#define TONEFERRY_CORE_DOMAIN_BUILD_INFO_HPP

#include <string_view>

namespace toneferry::core::domain {

[[nodiscard]] std::string_view project_name() noexcept;
[[nodiscard]] std::string_view project_version() noexcept;

} // namespace toneferry::core::domain

#endif // TONEFERRY_CORE_DOMAIN_BUILD_INFO_HPP
