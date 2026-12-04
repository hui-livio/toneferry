module toneferry.core.application;

import std;
import toneferry.core.domain;

namespace toneferry::core::application {
namespace {

std::string_view operationName(HostOperation operation) noexcept {
    switch (operation) {
    case HostOperation::Start:
        return "host.start";
    case HostOperation::Dispatch:
        return "host.dispatch";
    case HostOperation::Shutdown:
        return "host.shutdown";
    }
    return "host.unknown";
}

std::string_view errorName(domain::ErrorCode code) noexcept {
    using enum domain::ErrorCode;
    switch (code) {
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

std::string formatHostOperationLog(HostOperation operation, domain::OperationId requestId,
                                   domain::UtcTimePoint finishedAt, domain::SteadyDuration elapsed,
                                   const domain::Result<void>& result) {
    using namespace std::chrono;
    const auto timestamp = floor<milliseconds>(finishedAt.time_since_epoch()).count();
    const auto duration  = duration_cast<milliseconds>(std::max(elapsed, domain::SteadyDuration::zero())).count();
    return std::format(R"({{"timestamp":{},"requestId":"{}","providerId":null,"accountRef":null,)"
                       R"("operation":"{}","resultCode":"{}","durationMs":{}}})",
                       timestamp, requestId.value().toString(), operationName(operation),
                       result ? "Ok" : errorName(result.error().code), duration);
}

bool runLoggedHostOperation(std::ostream& sink, HostOperation operation,
                            const std::function<domain::Result<void>()>& action) {
    return runLoggedHostOperation(sink, operation, domain::OperationId{domain::Uuid::randomV4()}, action);
}

bool runLoggedHostOperation(std::ostream& sink, HostOperation operation, domain::OperationId requestId,
                            const std::function<domain::Result<void>()>& action) {
    const auto           start = domain::SteadyTimePoint::clock::now();
    domain::Result<void> result;
    try {
        result = action();
    } catch (...) {
        result = std::unexpected(
            domain::ServiceError{.code = domain::ErrorCode::Internal, .messageKey = {}, .safeDetails = {}});
    }
    const auto elapsed = domain::SteadyTimePoint::clock::now() - start;
    sink << formatHostOperationLog(operation, requestId, domain::UtcTimePoint::clock::now(), elapsed, result) << '\n';
    return result.has_value();
}

}  // namespace toneferry::core::application
