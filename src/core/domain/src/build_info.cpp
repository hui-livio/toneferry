#include "toneferry/core/domain/build_info.hpp"

#include "build_version.hpp"

namespace toneferry::core::domain {

std::string_view project_name() noexcept { return "ToneFerry"; }

std::string_view project_version() noexcept { return detail::build_version; }

}  // namespace toneferry::core::domain
