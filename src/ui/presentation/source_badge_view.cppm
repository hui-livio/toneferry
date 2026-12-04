export module toneferry.ui.presentation;

import std;
import toneferry.core.domain;

export namespace toneferry::ui::presentation {

/** Search metadata for one candidate, not an authorization to play or a committed playback binding. */
struct SourceBadgeView {
    core::domain::ProviderId         provider;
    std::string                      providerName;
    std::optional<std::string>       qualityLabel = std::nullopt;
    core::domain::SourceAvailability availability = core::domain::SourceAvailability::Unknown;
    core::domain::MediaExtent        extent       = core::domain::MediaExtent::Unknown;

    [[nodiscard]] bool showsPreviewLabel() const noexcept { return extent == core::domain::MediaExtent::Preview; }
};
} /* namespace toneferry::ui::presentation */
