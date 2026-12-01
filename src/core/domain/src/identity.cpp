#include "toneferry/core/domain/identity.hpp"

#include "uuid/uuid_backend.hpp"

namespace toneferry::core::domain {
namespace backend = detail::uuid_backend;

std::optional<Uuid> Uuid::parse(std::string_view text) noexcept {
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
    return std::string{text.data(), backend::textSize};
}

} // namespace toneferry::core::domain
