export module ToneFerry.Test.DomainProbe;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::test
{

/** Exercise the actual Domain ABI between the support library and a module-only consumer. */
[[nodiscard]] core::domain::Result<core::domain::TrackId> read_track_id(std::string_view text)
{
    if (auto uuid = core::domain::Uuid::parse(text))
    {
        return core::domain::TrackId{*uuid};
    }
    return std::unexpected(core::domain::ServiceError{
        .code_ = core::domain::ErrorCode::InvalidArgument, .messageKey_ = "test.invalid_track_id", .safeDetails_ = {}});
}

} /* namespace tone_ferry::test */
