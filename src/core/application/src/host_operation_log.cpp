module ToneFerry.Core.Application;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::application
{
namespace
{

std::string_view operation_name(HostOperation operation) noexcept
{
    switch (operation)
    {
    case HostOperation::Start:
        return "host.start";
    case HostOperation::Dispatch:
        return "host.dispatch";
    case HostOperation::Shutdown:
        return "host.shutdown";
    }
    return "host.unknown";
}

std::string_view error_name(domain::ErrorCode code) noexcept
{
    using enum domain::ErrorCode;
    switch (code)
    {
    case InvalidArgument:
        return "InvalidArgument";
    case InvalidState:
        return "InvalidState";
    case NotFound:
        return "NotFound";
    case Conflict:
        return "Conflict";
    case Cancelled:
        return "Cancelled";
    case DeadlineExceeded:
        return "DeadlineExceeded";
    case Busy:
        return "Busy";
    case Unsupported:
        return "Unsupported";
    case Unauthorized:
        return "Unauthorized";
    case Forbidden:
        return "Forbidden";
    case NetworkUnavailable:
        return "NetworkUnavailable";
    case RateLimited:
        return "RateLimited";
    case ProviderUnavailable:
        return "ProviderUnavailable";
    case ResolveFailed:
        return "ResolveFailed";
    case StreamOpenFailed:
        return "StreamOpenFailed";
    case DecodeFailed:
        return "DecodeFailed";
    case AudioDeviceUnavailable:
        return "AudioDeviceUnavailable";
    case StorageFailure:
        return "StorageFailure";
    case PluginFailure:
        return "PluginFailure";
    case IntegrityFailure:
        return "IntegrityFailure";
    case CredentialExpired:
        return "CredentialExpired";
    case ReauthRequired:
        return "ReauthRequired";
    case CredentialStoreUnavailable:
        return "CredentialStoreUnavailable";
    case AuthMethodUnsupported:
        return "AuthMethodUnsupported";
    case AuthActionExpired:
        return "AuthActionExpired";
    case AuthUserCancelled:
        return "AuthUserCancelled";
    case AuthInputInvalid:
        return "AuthInputInvalid";
    case AuthRateLimited:
        return "AuthRateLimited";
    case AuthBrowserCallbackRejected:
        return "AuthBrowserCallbackRejected";
    case AuthCredentialRejected:
        return "AuthCredentialRejected";
    case AuthProviderUnavailable:
        return "AuthProviderUnavailable";
    case OutcomeUnknown:
        return "OutcomeUnknown";
    case Internal:
        return "Internal";
    }
    return "UnknownError";
}

}  // namespace

std::string format_host_operation_log(HostOperation operation, domain::OperationId requestId,
                                      domain::UtcTimePoint finishedAt, domain::SteadyDuration elapsed,
                                      const domain::Result<void>& result)
{
    using namespace std::chrono;
    const auto timestamp = floor<milliseconds>(finishedAt.time_since_epoch()).count();
    const auto duration  = duration_cast<milliseconds>(std::max(elapsed, domain::SteadyDuration::zero())).count();
    return std::format(R"({{"timestamp":{},"requestId":"{}","providerId":null,"accountRef":null,)"
                       R"("operation":"{}","resultCode":"{}","durationMs":{}}})",
                       timestamp, requestId.value().to_string(), operation_name(operation),
                       result ? "Ok" : error_name(result.error().code_), duration);
}

bool run_logged_host_operation(std::ostream& sink, HostOperation operation,
                               const std::function<domain::Result<void>()>& action)
{
    return run_logged_host_operation(sink, operation, domain::OperationId{domain::Uuid::random_v4()}, action);
}

bool run_logged_host_operation(std::ostream& sink, HostOperation operation, domain::OperationId requestId,
                               const std::function<domain::Result<void>()>& action)
{
    const auto           start = domain::SteadyTimePoint::clock::now();
    domain::Result<void> result;
    try
    {
        result = action();
    }
    catch (...)
    {
        result = std::unexpected(
            domain::ServiceError{.code_ = domain::ErrorCode::Internal, .messageKey_ = {}, .safeDetails_ = {}});
    }
    const auto elapsed = domain::SteadyTimePoint::clock::now() - start;
    sink << format_host_operation_log(operation, requestId, domain::UtcTimePoint::clock::now(), elapsed, result)
         << '\n';
    return result.has_value();
}

}  // namespace tone_ferry::core::application
