module ToneFerry.Core.Domain;

import std;

namespace tone_ferry::core::domain
{

std::string_view project_name() noexcept
{
    return "ToneFerry";
}

std::string_view project_version() noexcept
{
    return TONE_FERRY_BUILD_VERSION;
}

} /* namespace tone_ferry::core::domain */
