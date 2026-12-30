module;
#include <cstdlib>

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

unsigned host_failure_call()
{
    constexpr auto kVariable = "TONEFERRY_TEST_UUID_FAILURE";
#ifdef _MSC_VER
    char        value[16]{};
    std::size_t length{};
    if (getenv_s(&length, value, sizeof(value), kVariable) != 0 || length == 0)
        return 0;
#else
    const auto* value = std::getenv(kVariable);
    if (!value)
        return 0;
#endif
    return static_cast<unsigned>(std::strtoul(value, nullptr, 10));
}

const unsigned kHostFailureCall{host_failure_call()};
} /* namespace */

Uuid::Bytes generate_v4()
{
    /* en: In the host fail exactly one call. The player fixture rejects an operation ID,
     * then a session ID, allows a retry, and rejects all subsequent requests.
     * zh_CN: 宿主仅失败一次。播放器用例先拒绝操作标识，再拒绝会话标识，允许重试后拒绝后续标识请求。 */
    static unsigned calls{};
    ++calls;
    if (kHostFailureCall ? calls == kHostFailureCall : (calls == 4 || calls == 6 || calls > 8))
        throw std::runtime_error{"private seed failure"};
    return kV4Bytes;
}

Uuid::Bytes generate_v7()
{
    /* en: Fail the second generator once to exercise partial initialization and retry.
     * zh_CN: 让第二种生成器首次失败，验证部分初始化后的重试。 */
    static bool failed{};
    if (!kHostFailureCall && !std::exchange(failed, true))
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
