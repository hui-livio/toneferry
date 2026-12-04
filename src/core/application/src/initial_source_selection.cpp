#include "toneferry/core/application/initial_source_selection.hpp"

import std;

namespace toneferry::core::application {
InitialSourceSelection::InitialSourceSelection(std::span<const SourceProbe> candidates, domain::SteadyTimePoint cutoff,
                                               domain::CancellationView lifetime)
    : cutoff_(cutoff), lifetime_(std::move(lifetime)) {
    candidates_.reserve(candidates.size());
    for (const auto& probe : candidates)
        candidates_.push_back({probe});
}

bool InitialSourceSelection::confirm(std::size_t index, const ProviderReplyScope& dispatched, SourceGrade grade,
                                     domain::SteadyTimePoint receivedAt) noexcept {
    if (lifetime_.isCancelled() || decision_.complete || receivedAt >= cutoff_ || index >= candidates_.size() ||
        candidates_[index].probe.scope != dispatched || candidates_[index].confirmed)
        return false;
    candidates_[index].confirmed = grade;
    return true;
}

InitialSourceSelection::Decision InitialSourceSelection::poll(domain::SteadyTimePoint now) noexcept {
    if (lifetime_.isCancelled())
        return {.complete = true, .winner = std::nullopt};
    if (decision_.complete)
        return decision_;
    std::optional<std::size_t> best;
    auto                       grade = SourceGrade::Unplayable;
    for (std::size_t i = 0; i < candidates_.size(); ++i) {
        if (auto actual = candidates_[i].confirmed; actual && *actual > grade) {
            best  = i;
            grade = *actual;
        }
    }
    if (now < cutoff_) {
        for (std::size_t i = 0; i < candidates_.size(); ++i) {
            const auto& [probe, confirmed] = candidates_[i];
            if (!confirmed && (probe.ceiling > grade || (best && i < *best && probe.ceiling == grade)))
                return {};
        }
    }
    decision_ = {.complete = true, .winner = best};
    return decision_;
}
} /* namespace toneferry::core::application */
