module ToneFerry.Core.Domain;

import std;
import :UuidBackend;

namespace tone_ferry::core::domain::detail::uuid_backend
{
namespace
{
/* These two fixed markers test backend selection and linkage, not UUID generation. */
constexpr Uuid::Bytes kV4Bytes{0, 0, 0, 0, 0, 0, 0x40, 0, 0x80, 0, 0, 0, 0, 0, 0, 1};
constexpr Uuid::Bytes kV7Bytes{0, 0, 0, 0, 0, 0, 0x70, 0, 0x80, 0, 0, 0, 0, 0, 0, 2};
constexpr auto        kV4Text = std::to_array("00000000-0000-4000-8000-000000000001");
constexpr auto        kV7Text = std::to_array("00000000-0000-7000-8000-000000000002");
} /* namespace */

Uuid::Bytes generate_v4() noexcept
{
    return kV4Bytes;
}

Uuid::Bytes generate_v7() noexcept
{
    return kV7Bytes;
}

std::optional<Uuid::Bytes> parse(std::string_view text) noexcept
{
    if (text == kV4Text.data())
        return kV4Bytes;
    if (text == kV7Text.data())
        return kV7Bytes;
    return std::nullopt;
}

Text format(const Uuid::Bytes& bytes) noexcept
{
    if (bytes == kV4Bytes)
        return kV4Text;
    if (bytes == kV7Bytes)
        return kV7Text;
    return {};
}

} /* namespace tone_ferry::core::domain::detail::uuid_backend */
