module ToneFerry.Core.Domain:UuidBackend;

import std;
import :Identity;

/**
 * @brief Defines the contract for the selected UUID backend.
 * zh_CN: 构建时只选择一个后端，返回标准 UUID 字节序而非平台结构体布局。
 */
namespace tone_ferry::core::domain::detail::uuid_backend {

/**
 * @brief Defines the canonical UUID text length.
 * zh_CN: 标准 UUID 文本不含终止符为 36 字节；格式化缓冲区额外保留一个字节。
 */
inline constexpr std::size_t kTextSize = 36;
using Text                             = std::array<char, kTextSize + 1>;

/**
 * @brief Generates a random UUID v4.
 * zh_CN: 生成随机 UUID v4。
 */
[[nodiscard]] Uuid::Bytes generate_v4() noexcept;
/**
 * @brief Generates a UUID v7 with Unix milliseconds in the first 48 bits.
 * zh_CN: 生成首 48 位为 Unix 毫秒时间戳的 UUID v7。
 */
[[nodiscard]] Uuid::Bytes generate_v7() noexcept;

/**
 * @brief Parses a canonical UUID string.
 * zh_CN: 上层已校验长度；后端接受大小写，拒绝非标准分组，不依赖 NUL 终止符。
 */
[[nodiscard]] std::optional<Uuid::Bytes> parse(std::string_view text) noexcept;
/**
 * @brief Returns canonical lowercase, hyphenated text with a trailing NUL.
 * zh_CN: 生成小写、带连字符的标准文本，并在末尾补 NUL。
 */
[[nodiscard]] Text format(const Uuid::Bytes& bytes) noexcept;

} /* namespace tone_ferry::core::domain::detail::uuid_backend */
