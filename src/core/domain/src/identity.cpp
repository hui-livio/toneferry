#include "toneferry/core/domain/identity.hpp"

#include "toneferry/core/domain/detail/uuid/uuid_backend.hpp"

namespace toneferry::core::domain {
namespace backend = detail::uuid_backend;

std::optional<Uuid> Uuid::parse(std::string_view text) noexcept {
    // 公共层统一拒绝错误长度，避免不同后端接受不一致的输入。
    // Reject invalid lengths at the API boundary so all backends behave the same way.
    if (text.size() != backend::textSize) {
        return std::nullopt;
    }
    const auto bytes = backend::parse(text);
    if (!bytes) {
        return std::nullopt;
    }
    return Uuid{*bytes};
}

Uuid Uuid::randomV4() noexcept { return Uuid{backend::generateV4()}; }

Uuid Uuid::timeV7() noexcept { return Uuid{backend::generateV7()}; }

std::string Uuid::toString() const {
    const auto text = backend::format(bytes_);
    // 固定长度不包含后端缓冲区的 NUL，保持持久化格式一致。
    // Use the fixed text length, excluding the backend buffer's NUL terminator.
    return std::string{text.data(), backend::textSize};
}

}  // namespace toneferry::core::domain
