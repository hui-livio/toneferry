#ifndef TONEFERRY_CORE_DOMAIN_SERVICE_ERROR_HPP
#define TONEFERRY_CORE_DOMAIN_SERVICE_ERROR_HPP

#include "toneferry/core/domain/identity.hpp"

#include <expected>
#include <map>

namespace toneferry::core::domain {

enum class ErrorCode : std::uint8_t {
    InvalidArgument,
    InvalidState,
    NotFound,
    Conflict,
    Cancelled,
    DeadlineExceeded,
    Busy,
    Unsupported,
    Unauthorized,
    Forbidden,
    NetworkUnavailable,
    RateLimited,
    ProviderUnavailable,
    ResolveFailed,
    StreamOpenFailed,
    DecodeFailed,
    AudioDeviceUnavailable,
    StorageFailure,
    PluginFailure,
    IntegrityFailure,
    CredentialExpired,
    ReauthRequired,
    CredentialStoreUnavailable,
    AuthMethodUnsupported,
    AuthActionExpired,
    AuthUserCancelled,
    AuthInputInvalid,
    AuthRateLimited,
    AuthBrowserCallbackRejected,
    AuthCredentialRejected,
    AuthProviderUnavailable,
    OutcomeUnknown,
    Internal,
};

struct ServiceError {
    ErrorCode code = ErrorCode::Internal;
    std::string messageKey;
    bool retryable = false;
    bool userActionRequired = false;
    std::optional<ProviderId> provider = std::nullopt;
    std::optional<SourceId> source = std::nullopt;
    std::optional<OperationId> operation = std::nullopt;
    // Producers must allowlist these fields; never include raw diagnostics or secrets.
    std::map<std::string, std::string> safeDetails;
};

template <typename T> using Result = std::expected<T, ServiceError>;

} // namespace toneferry::core::domain

#endif // TONEFERRY_CORE_DOMAIN_SERVICE_ERROR_HPP
