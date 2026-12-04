export module toneferry.test.domain_probe;

import std;
import toneferry.core.domain;

export namespace toneferry::test {

/** Exercise the actual Domain ABI between the support library and a module-only consumer. */
[[nodiscard]] core::domain::Result<core::domain::TrackId> readTrackId(std::string_view text) {
    if (auto uuid = core::domain::Uuid::parse(text)) {
        return core::domain::TrackId{*uuid};
    }
    return std::unexpected(core::domain::ServiceError{
        .code = core::domain::ErrorCode::InvalidArgument, .messageKey = "test.invalid_track_id", .safeDetails = {}});
}

} /* namespace toneferry::test */
