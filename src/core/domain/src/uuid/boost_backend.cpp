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

Uuid::Bytes generate_v4() noexcept
{
    thread_local boost::uuids::random_generator generator{};
    return bytes_of(generator());
}

Uuid::Bytes generate_v7() noexcept
{
    /* en: Keep the per-thread sequence across calls in the same millisecond.
     * zh_CN: 保留每个线程在同一毫秒内多次调用时的序列状态。 */
    thread_local boost::uuids::time_generator_v7 generator{};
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
