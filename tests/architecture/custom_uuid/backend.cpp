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

Uuid::Bytes generate_v4()
{
    /* en: Allow two initialization attempts and one round trip before failing during host operations.
     * zh_CN: 两次初始化和一次往返验证之后，在宿主操作期间触发失败。 */
    static unsigned calls{};
    if (++calls > 3)
        throw std::runtime_error{"private seed failure"};
    return kV4Bytes;
}

Uuid::Bytes generate_v7()
{
    /* en: Fail the second generator once to exercise partial initialization and retry.
     * zh_CN: 让第二种生成器首次失败，验证部分初始化后的重试。 */
    static bool failed{};
    if (!std::exchange(failed, true))
    {
        throw std::runtime_error{"test UUID seed unavailable"};
    }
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
