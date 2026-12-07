module ToneFerry.Core.Plugin:BundlePath;

import std;

namespace tone_ferry::core::plugin
{

/**
 * @brief Checks whether a relative bundle path has safe segments.
 * zh_CN: 仅接受用斜杠分隔的相对路径；拒绝空路径、空段、点段、冒号、反斜杠和 NUL。
 */
inline bool is_safe_bundle_path(std::string_view path)
{
    if (path.empty() || path.starts_with('/') || path.ends_with('/') || path.contains('\\') || path.contains('\0'))
    {
        return false;
    }

    std::size_t segmentStart = 0;
    while (segmentStart < path.size())
    {
        const auto separator  = path.find('/', segmentStart);
        const auto segmentEnd = separator == std::string_view::npos ? path.size() : separator;
        const auto segment    = path.substr(segmentStart, segmentEnd - segmentStart);
        if (segment.empty() || segment == "." || segment == ".." || segment.contains(':'))
        {
            return false;
        }
        if (separator == std::string_view::npos)
        {
            break;
        }
        segmentStart = separator + 1;
    }
    return true;
}

} /* namespace tone_ferry::core::plugin */
