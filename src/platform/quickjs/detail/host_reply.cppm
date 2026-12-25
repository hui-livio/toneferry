module ToneFerry.Platform.QuickJS:HostReply;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.QuickJS.Protocol;

namespace tone_ferry::platform::quickjs::detail
{
namespace domain = core::domain;

/* en: Only stable codes and sanitized message keys cross the worker boundary.
   zh_CN: 仅将稳定错误码和经过筛选的消息键传给 Worker。 */
std::string_view media_error_code(domain::ErrorCode code) noexcept
{
    using enum domain::ErrorCode;
    switch (code)
    {
    case InvalidArgument:
        return "invalid_argument";
    case InvalidState:
        return "invalid_state";
    case NotFound:
        return "not_found";
    case Conflict:
        return "conflict";
    case Cancelled:
        return "cancelled";
    case DeadlineExceeded:
        return "deadline_exceeded";
    case Busy:
        return "busy";
    case Unsupported:
        return "unsupported";
    case Unauthorized:
        return "unauthorized";
    case Forbidden:
        return "forbidden";
    case NetworkUnavailable:
        return "network_unavailable";
    case RateLimited:
        return "rate_limited";
    case ProviderUnavailable:
        return "provider_unavailable";
    case ResolveFailed:
        return "resolve_failed";
    case StreamOpenFailed:
        return "stream_open_failed";
    case DecodeFailed:
        return "decode_failed";
    case AudioDeviceUnavailable:
        return "audio_device_unavailable";
    case StorageFailure:
        return "storage_failure";
    case PluginFailure:
        return "plugin_failure";
    case IntegrityFailure:
        return "integrity_failure";
    case CredentialExpired:
        return "credential_expired";
    case ReauthRequired:
        return "reauth_required";
    case CredentialStoreUnavailable:
        return "credential_store_unavailable";
    case AuthMethodUnsupported:
        return "auth_method_unsupported";
    case AuthActionExpired:
        return "auth_action_expired";
    case AuthUserCancelled:
        return "auth_user_cancelled";
    case AuthInputInvalid:
        return "auth_input_invalid";
    case AuthRateLimited:
        return "auth_rate_limited";
    case AuthBrowserCallbackRejected:
        return "auth_browser_callback_rejected";
    case AuthCredentialRejected:
        return "auth_credential_rejected";
    case AuthProviderUnavailable:
        return "auth_provider_unavailable";
    case OutcomeUnknown:
        return "outcome_unknown";
    case Internal:
        return "internal";
    }
    return "internal";
}

MediaReply media_error(const domain::ServiceError& error)
{
    MediaReply reply{.retryable_ = error.retryable_, .userActionRequired_ = error.userActionRequired_};
    std::ranges::copy(media_error_code(error.code_), reply.code_.begin());
    const auto reason{error.safeDetails_.find("reason")};
    const bool quota{error.code_ == domain::ErrorCode::StorageFailure && reason != error.safeDetails_.end() &&
                     reason->second == "StorageQuotaExceeded"};
    const std::string_view key{quota ? std::string_view{"plugin.storage_quota_exceeded"} : error.messageKey_};
    const bool             stableKey{
        !key.empty() && key.size() < reply.messageKey_.size() && std::ranges::all_of(key, [](char value) {
            return (value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') || value == '_' || value == '.';
        })};
    std::ranges::copy(stableKey ? key : "local_media.host_failure", reply.messageKey_.begin());
    return reply;
}

} /* namespace tone_ferry::platform::quickjs::detail */
