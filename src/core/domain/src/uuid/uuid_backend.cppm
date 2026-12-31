module ToneFerry.Core.Domain:UuidBackend;

import std;
import :Identity;

/**
 * @brief Defines the contract for the selected UUID backend.
 * zh_CN: 构建时只选择一个后端，返回标准 UUID 字节序而非平台结构体布局。
 */
namespace tone_ferry::core::domain::detail::uuid_backend
{

/**
 * @brief Defines the canonical UUID text length.
 * zh_CN: 标准 UUID 文本不含终止符为 36 字节；格式化缓冲区额外保留一个字节。
 */
inline constexpr std::size_t kTextSize = 36;
using Text                             = std::array<char, kTextSize + 1>;

/**
 * en: Generate a random UUID v4. Initialization failures propagate to the caller.
 * zh_CN: 生成随机 UUID v4，初始化异常向调用方传播。
 */
[[nodiscard]] Uuid::Bytes generate_v4();
/**
 * en: Generate v7 with Unix milliseconds in the first 48 bits. Initialization failures propagate.
 * zh_CN: 生成首 48 位为 Unix 毫秒时间戳的 UUID v7，初始化异常向调用方传播。
 */
[[nodiscard]] Uuid::Bytes generate_v7();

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
