#ifndef TONEFERRY_CORE_DOMAIN_UUID_BACKEND_HPP
#define TONEFERRY_CORE_DOMAIN_UUID_BACKEND_HPP

#include "toneferry/core/domain/identity.hpp"

namespace toneferry::core::domain::detail::uuid_backend {

inline constexpr std::size_t textSize = 36;
using Text = std::array<char, textSize + 1>;

// Exactly one backend implements these functions. The bytes follow UUID wire order,
// not the in-memory layout of any native platform UUID struct.
[[nodiscard]] Uuid::Bytes generateV4() noexcept;
[[nodiscard]] Uuid::Bytes generateV7() noexcept;

// Uuid::parse checks the length first. Parsing accepts either hex case and
// rejects noncanonical grouping. The view need not be NUL-terminated.
[[nodiscard]] std::optional<Uuid::Bytes> parse(std::string_view text) noexcept;
// Return the canonical lowercase, hyphenated text with a trailing NUL.
[[nodiscard]] Text format(const Uuid::Bytes& bytes) noexcept;

} // namespace toneferry::core::domain::detail::uuid_backend

#endif // TONEFERRY_CORE_DOMAIN_UUID_BACKEND_HPP
