module toneferry.core.domain;

import std;

namespace toneferry::core::domain {

std::string_view project_name() noexcept { return "ToneFerry"; }

std::string_view project_version() noexcept { return TONEFERRY_BUILD_VERSION; }

} /* namespace toneferry::core::domain */
