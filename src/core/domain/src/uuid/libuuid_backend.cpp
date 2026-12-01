#include "uuid/uuid_backend.hpp"

#include <uuid.h>

namespace toneferry::core::domain::detail::uuid_backend {

static_assert(sizeof(uuid_t) == Uuid::byteCount);
static_assert(UUID_STR_LEN == textSize + 1);

Uuid::Bytes generateV4() noexcept {
    Uuid::Bytes bytes{};
    uuid_generate_random(bytes.data());
    return bytes;
}

Uuid::Bytes generateV7() noexcept {
    Uuid::Bytes bytes{};
    uuid_generate_time_v7(bytes.data());
    return bytes;
}

std::optional<Uuid::Bytes> parse(std::string_view text) noexcept {
    Uuid::Bytes bytes{};
    if (uuid_parse_range(text.data(), text.data() + text.size(), bytes.data()) != 0) {
        return std::nullopt;
    }
    return bytes;
}

Text format(const Uuid::Bytes& bytes) noexcept {
    Text text{};
    uuid_unparse_lower(bytes.data(), text.data());
    return text;
}

} // namespace toneferry::core::domain::detail::uuid_backend
