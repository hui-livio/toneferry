module ToneFerry.Core.Application;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::application
{
InitialSourceSelection::InitialSourceSelection(std::span<const SourceProbe> candidates, domain::SteadyTimePoint cutoff,
                                               domain::CancellationView lifetime)
    : cutoff_(cutoff), lifetime_(std::move(lifetime))
{
    candidates_.reserve(candidates.size());
    for (const auto& probe : candidates)
        candidates_.push_back({probe});
}

bool InitialSourceSelection::confirm(std::size_t index, const ProviderReplyScope& dispatched, SourceGrade grade,
                                     domain::SteadyTimePoint receivedAt) noexcept
{
    if (lifetime_.is_cancelled() || decision_.complete_ || receivedAt >= cutoff_ || index >= candidates_.size() ||
        candidates_[index].probe_.scope_ != dispatched || candidates_[index].confirmed_)
        return false;
    candidates_[index].confirmed_ = grade;
    return true;
}

InitialSourceSelection::Decision InitialSourceSelection::poll(domain::SteadyTimePoint now) noexcept
{
    if (lifetime_.is_cancelled())
        return {.complete_ = true, .winner_ = std::nullopt};
    if (decision_.complete_)
        return decision_;
    std::optional<std::size_t> best;
    auto                       grade = SourceGrade::Unplayable;
    for (std::size_t i = 0; i < candidates_.size(); ++i)
    {
        if (auto actual = candidates_[i].confirmed_; actual && *actual > grade)
        {
            best  = i;
            grade = *actual;
        }
    }
    if (now < cutoff_)
    {
        for (std::size_t i = 0; i < candidates_.size(); ++i)
        {
            const auto& [probe, confirmed] = candidates_[i];
            if (!confirmed && (probe.ceiling_ > grade || (best && i < *best && probe.ceiling_ == grade)))
                return {};
        }
    }
    decision_ = {.complete_ = true, .winner_ = best};
    return decision_;
}
} /* namespace tone_ferry::core::application */
