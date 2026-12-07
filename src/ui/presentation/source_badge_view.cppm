export module ToneFerry.UI.Presentation;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::ui::presentation
{

/** Search metadata for one candidate, not an authorization to play or a committed playback binding. */
struct SourceBadgeView
{
    core::domain::ProviderId         provider_;
    std::string                      providerName_;
    std::optional<std::string>       qualityLabel_ = std::nullopt;
    core::domain::SourceAvailability availability_ = core::domain::SourceAvailability::Unknown;
    core::domain::MediaExtent        extent_       = core::domain::MediaExtent::Unknown;

    [[nodiscard]] bool shows_preview_label() const noexcept
    {
        return extent_ == core::domain::MediaExtent::Preview;
    }
};
} /* namespace tone_ferry::ui::presentation */
