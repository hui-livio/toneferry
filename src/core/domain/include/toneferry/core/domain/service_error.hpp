#ifndef TONEFERRY_CORE_DOMAIN_SERVICE_ERROR_HPP
#define TONEFERRY_CORE_DOMAIN_SERVICE_ERROR_HPP

#include "toneferry/core/domain/identity.hpp"

#include <expected>
#include <map>

namespace toneferry::core::domain {

/// 稳定的错误分类；对外使用名称，不依赖枚举整数。
/// Stable error categories; external contracts use names, not numeric enum values.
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
    // 外部系统可能已接受操作，本地无法确认结果。 / External outcome could not be confirmed.
    OutcomeUnknown,
    Internal,
};

/// 可跨模块传递的结构化错误，不携带原始异常或敏感数据。
/// Structured error for module boundaries; carries no raw exception or sensitive payload.
struct ServiceError {
    ErrorCode code = ErrorCode::Internal;
    /// 本地化键，不是用于控制流程的自由文本。
    /// Localization key, not free-form text for control flow.
    std::string messageKey;
    /// 允许考虑重试；实际重试仍受操作语义和预算约束。
    /// A retry may be considered, subject to operation semantics and remaining budget.
    bool retryable = false;
    /// 需要用户操作才能处理或继续。 / User action is required to resolve or continue.
    bool userActionRequired = false;
    // 可选的错误关联 ID，不放令牌、临时 URL 或响应内容。
    // Optional correlation IDs, not tokens, temporary URLs, or response contents.
    std::optional<ProviderId>  provider  = std::nullopt;
    std::optional<SourceId>    source    = std::nullopt;
    std::optional<OperationId> operation = std::nullopt;
    /// 生产方只填允许列表中的字段，不写入原始诊断或凭证。
    /// Producers must allowlist these fields; never include raw diagnostics or secrets.
    std::map<std::string, std::string> safeDetails;
};

/// 成功时携带 T，失败时携带结构化错误；无载荷成功使用 Result<void>。
/// Holds T on success or a structured error on failure; use Result<void> for payload-free success.
template <typename T> using Result = std::expected<T, ServiceError>;

}  // namespace toneferry::core::domain

#endif  // TONEFERRY_CORE_DOMAIN_SERVICE_ERROR_HPP
