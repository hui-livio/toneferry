#pragma once

#include <cstddef>
#include <string_view>

namespace toneferry::core::plugin {

/**
 * @brief Checks whether a relative bundle path has safe segments.
 * zh_CN: 仅接受用斜杠分隔的相对路径；拒绝空路径、空段、点段、冒号、反斜杠和 NUL。
 */
inline bool isSafeBundlePath(std::string_view path) {
    if (path.empty() || path.front() == '/' || path.back() == '/' || path.find('\\') != std::string_view::npos ||
        path.find('\0') != std::string_view::npos) {
        return false;
    }

    std::size_t segmentStart = 0;
    while (segmentStart < path.size()) {
        const auto separator  = path.find('/', segmentStart);
        const auto segmentEnd = separator == std::string_view::npos ? path.size() : separator;
        const auto segment    = path.substr(segmentStart, segmentEnd - segmentStart);
        if (segment.empty() || segment == "." || segment == ".." || segment.find(':') != std::string_view::npos) {
            return false;
        }
        if (separator == std::string_view::npos) {
            break;
        }
        segmentStart = separator + 1;
    }
    return true;
}

}  // namespace toneferry::core::plugin
