module;

#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/time_generator_v7.hpp>
#include <boost/uuid/uuid_io.hpp>

module ToneFerry.Core.Domain;

import std;
import :UuidBackend;

namespace tone_ferry::core::domain::detail::uuid_backend
{
namespace
{
Uuid::Bytes bytes_of(const boost::uuids::uuid& value) noexcept
{
    /* en: Copy canonical octets, independent of the Windows GUID field layout.
     * zh_CN: 按标准字节序复制，不依赖 Windows GUID 的字段布局。 */
    static_assert(boost::uuids::uuid::static_size() == Uuid::kByteCount);
    Uuid::Bytes bytes{};
    std::ranges::copy(value, bytes.begin());
    return bytes;
}
}  // namespace

Uuid::Bytes generate_v4()
{
    /* en: Seed once during startup. Worker threads share the state under the same lock.
     * zh_CN: 启动时仅初始化一次随机源，工作线程在同一把锁下共享生成器状态。 */
    static boost::uuids::random_generator generator{};
    static std::mutex                     mutex;
    const std::scoped_lock                lock{mutex};
    return bytes_of(generator());
}

Uuid::Bytes generate_v7()
{
    /* en: Serialize updates to the sequence that disambiguates calls within one millisecond.
     * zh_CN: 串行更新序列状态，用于区分同一毫秒内的多次调用。 */
    static boost::uuids::time_generator_v7 generator{};
    static std::mutex                      mutex;
    const std::scoped_lock                 lock{mutex};
    return bytes_of(generator());
}

std::optional<Uuid::Bytes> parse(std::string_view text) noexcept
{
    boost::uuids::uuid value{};
    const auto         end{text.data() + text.size()};
    const auto         result{boost::uuids::from_chars(text.data(), end, value)};
    if (!result || result.ptr != end)
    {
        return std::nullopt;
    }
    return bytes_of(value);
}

Text format(const Uuid::Bytes& bytes) noexcept
{
    boost::uuids::uuid value{};
    std::ranges::copy(bytes, value.begin());
    Text text{};
    boost::uuids::to_chars(value, text.data(), text.data() + kTextSize);
    return text;
}

} /* namespace tone_ferry::core::domain::detail::uuid_backend */
