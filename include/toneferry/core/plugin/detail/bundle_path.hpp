#pragma once

#include <cstddef>
#include <string_view>

namespace toneferry::core::plugin {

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
