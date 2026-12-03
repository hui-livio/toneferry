#include "toneferry/core/domain/build_info.hpp"

#include "toneferry/core/domain/detail/build_version.hpp"

namespace toneferry::core::domain {

std::string_view project_name() noexcept { return "ToneFerry"; }

std::string_view project_version() noexcept { return detail::build_version; }

}  // namespace toneferry::core::domain
