module toneferry.core.domain;

import std;
import :uuid_backend;

namespace toneferry::core::domain::detail::uuid_backend {
namespace {
/* These two fixed markers test backend selection and linkage, not UUID generation. */
constexpr Uuid::Bytes v4Bytes{0, 0, 0, 0, 0, 0, 0x40, 0, 0x80, 0, 0, 0, 0, 0, 0, 1};
constexpr Uuid::Bytes v7Bytes{0, 0, 0, 0, 0, 0, 0x70, 0, 0x80, 0, 0, 0, 0, 0, 0, 2};
constexpr auto        v4Text = std::to_array("00000000-0000-4000-8000-000000000001");
constexpr auto        v7Text = std::to_array("00000000-0000-7000-8000-000000000002");
} /* namespace */

Uuid::Bytes generateV4() noexcept { return v4Bytes; }
Uuid::Bytes generateV7() noexcept { return v7Bytes; }

std::optional<Uuid::Bytes> parse(std::string_view text) noexcept {
    if (text == v4Text.data())
        return v4Bytes;
    if (text == v7Text.data())
        return v7Bytes;
    return std::nullopt;
}

Text format(const Uuid::Bytes& bytes) noexcept {
    if (bytes == v4Bytes)
        return v4Text;
    if (bytes == v7Bytes)
        return v7Text;
    return {};
}

} /* namespace toneferry::core::domain::detail::uuid_backend */
