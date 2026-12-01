#ifndef TONEFERRY_CORE_DOMAIN_UUID_BACKEND_HPP
#define TONEFERRY_CORE_DOMAIN_UUID_BACKEND_HPP

#include "toneferry/core/domain/identity.hpp"

namespace toneferry::core::domain::detail::uuid_backend {

// 标准 UUID 文本不含终止符为 36 字节；格式化缓冲区额外保留一个字节。
// Canonical UUID text uses 36 bytes; the format buffer reserves one more for the terminator.
inline constexpr std::size_t textSize = 36;
using Text                            = std::array<char, textSize + 1>;

// 构建时只选择一个后端，返回标准 UUID 字节序而非平台结构体布局。
// A build selects exactly one backend; it returns UUID wire order, not native struct layout.

/// 生成随机 UUID v4。 / Generates a random UUID v4.
[[nodiscard]] Uuid::Bytes generateV4() noexcept;
/// 生成首 48 位为 Unix 毫秒时间戳的 UUID v7。
/// Generates a UUID v7 with Unix milliseconds in the first 48 bits.
[[nodiscard]] Uuid::Bytes generateV7() noexcept;

/// 上层已校验长度；后端接受大小写，拒绝非标准分组，不依赖 NUL 终止符。
/// The caller checks length. Accept either hex case, reject noncanonical grouping,
/// and do not rely on a NUL terminator.
[[nodiscard]] std::optional<Uuid::Bytes> parse(std::string_view text) noexcept;
/// 生成小写、带连字符的标准文本，并在末尾补 NUL。
/// Returns canonical lowercase, hyphenated text with a trailing NUL.
[[nodiscard]] Text format(const Uuid::Bytes& bytes) noexcept;

}  // namespace toneferry::core::domain::detail::uuid_backend

#endif  // TONEFERRY_CORE_DOMAIN_UUID_BACKEND_HPP
