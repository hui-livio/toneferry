#pragma once

#include "toneferry/core/domain/media_variant.hpp"
#include "toneferry/core/domain/operation_context.hpp"

#include <span>
#include <vector>

namespace toneferry::core::application {

/** A confirmed grade or a conservative upper bound for an unresolved candidate. */
enum class SourceGrade : std::uint8_t { Unplayable, Preview, Full, HighFull, LosslessFull };
[[nodiscard]] constexpr SourceGrade confirmedGrade(domain::MediaExtent extent, domain::MediaQuality quality) noexcept {
    if (extent == domain::MediaExtent::Preview)
        return SourceGrade::Preview;
    if (extent != domain::MediaExtent::FullTrack)
        return SourceGrade::Unplayable;
    if (quality == domain::MediaQuality::Lossless)
        return SourceGrade::LosslessFull;
    if (quality == domain::MediaQuality::High)
        return SourceGrade::HighFull;
    return SourceGrade::Full;
}

/** Captured by the host at dispatch (never taken from a plugin reply). For a service-owned account,
 * account stays empty and authEpoch identifies the current local authorization session. */
struct ProviderReplyScope {
    domain::OperationId              operation;
    domain::ProviderId               provider;
    std::optional<domain::AccountId> account;
    std::uint64_t                    authEpoch;
    bool operator==(const ProviderReplyScope&) const = default;
};
struct SourceProbe {
    ProviderReplyScope scope;
    SourceGrade        ceiling = SourceGrade::LosslessFull;
};

/** Music-domain, single-operation decision. Index order breaks ties (provider preference, stable key).
 * Only supply authorized/playable confirmations. The cutoff is a probe sub-deadline, not an extension
 * to the parent operation. Caller polls on completion and on timer; drops the operation on cancellation.
 */
class InitialSourceSelection {
public:
    struct Decision {
        bool                       complete = false;
        std::optional<std::size_t> winner   = std::nullopt;
    };
    InitialSourceSelection(std::span<const SourceProbe> candidates, domain::SteadyTimePoint cutoff,
                           domain::CancellationView lifetime);
    [[nodiscard]] bool confirm(std::size_t index, const ProviderReplyScope& dispatched, SourceGrade grade,
                               domain::SteadyTimePoint receivedAt) noexcept;
    [[nodiscard]] Decision poll(domain::SteadyTimePoint now) noexcept;

private:
    struct Candidate {
        SourceProbe                probe;
        std::optional<SourceGrade> confirmed = std::nullopt;
    };
    std::vector<Candidate>   candidates_;
    domain::SteadyTimePoint  cutoff_;
    domain::CancellationView lifetime_;
    Decision                 decision_;
};

} /* namespace toneferry::core::application */
