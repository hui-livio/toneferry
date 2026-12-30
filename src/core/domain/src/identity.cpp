module ToneFerry.Core.Domain;

import std;
import :UuidBackend;

namespace tone_ferry::core::domain
{
namespace backend = detail::uuid_backend;

std::optional<Uuid> Uuid::parse(std::string_view text) noexcept
{
    /* 公共层统一拒绝错误长度，避免不同后端接受不一致的输入。
     * Reject invalid lengths at the API boundary so all backends behave the same way. */
    if (text.size() != backend::kTextSize)
    {
        return std::nullopt;
    }
    const auto bytes = backend::parse(text);
    if (!bytes)
    {
        return std::nullopt;
    }
    return Uuid{*bytes};
}

bool Uuid::initialize_generation() noexcept
{
    try
    {
        static_cast<void>(random_v4());
        static_cast<void>(time_v7());
        return true;
    }
    catch (...)
    {
        /* en: Never substitute a shared or predictable identifier after a seeding failure.
         * zh_CN: 随机源初始化失败时，禁止用固定或可预测的标识符代替。 */
        return false;
    }
}

Uuid Uuid::random_v4()
{
    return Uuid{backend::generate_v4()};
}

Uuid Uuid::time_v7()
{
    return Uuid{backend::generate_v7()};
}

std::string Uuid::to_string() const
{
    const auto text = backend::format(bytes_);
    /* 固定长度不包含后端缓冲区的 NUL，保持持久化格式一致。
     * Use the fixed text length, excluding the backend buffer's NUL terminator. */
    return std::string{text.data(), backend::kTextSize};
}

} /* namespace tone_ferry::core::domain */
