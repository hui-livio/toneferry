module;

#include <uuid.h>

module ToneFerry.Core.Domain;

import std;
import :UuidBackend;

namespace tone_ferry::core::domain::detail::uuid_backend
{

/* 编译时确认系统库与私有接口使用相同大小的字节和文本缓冲区。
 * Verify buffer sizes at compile time before passing storage directly to libuuid. */
static_assert(sizeof(uuid_t) == Uuid::kByteCount);
static_assert(UUID_STR_LEN == kTextSize + 1);

Uuid::Bytes generate_v4() noexcept
{
    Uuid::Bytes bytes{};
    uuid_generate_random(bytes.data());
    return bytes;
}

Uuid::Bytes generate_v7() noexcept
{
    Uuid::Bytes bytes{};
    uuid_generate_time_v7(bytes.data());
    return bytes;
}

std::optional<Uuid::Bytes> parse(std::string_view text) noexcept
{
    Uuid::Bytes bytes{};
    /* string_view 不保证 NUL 结尾；传入明确的起止地址，不读视图范围外的字节。
     * A string_view may not end in NUL; pass explicit bounds to constrain reads to the view. */
    if (uuid_parse_range(text.data(), text.data() + text.size(), bytes.data()) != 0)
    {
        return std::nullopt;
    }
    return bytes;
}

Text format(const Uuid::Bytes& bytes) noexcept
{
    Text text{};
    uuid_unparse_lower(bytes.data(), text.data());
    return text;
}

} /* namespace tone_ferry::core::domain::detail::uuid_backend */
