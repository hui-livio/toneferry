export module ToneFerry.Core.Domain:ServiceError;

import std;

import :Identity;

export namespace tone_ferry::core::domain
{

/**
 * @brief Stable error categories; external contracts use names, not numeric enum values.
 * zh_CN: 稳定的错误分类；对外使用名称，不依赖枚举整数。
 */
enum class ErrorCode : std::uint8_t
{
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
    /**
     * @brief External outcome could not be confirmed.
     * zh_CN: 外部系统可能已接受操作，本地无法确认结果。
     */
    OutcomeUnknown,
    Internal,
};

/**
 * @brief Structured error for module boundaries; carries no raw exception or sensitive payload.
 * zh_CN: 可跨模块传递的结构化错误，不携带原始异常或敏感数据。
 */
struct ServiceError
{
    ErrorCode code_ = ErrorCode::Internal;
    /**
     * @brief Identifies the user-facing message to localize.
     * zh_CN: 本地化键，不是用于控制流程的自由文本。
     */
    std::string messageKey_;
    /**
     * @brief Indicates whether a retry may be considered.
     * zh_CN: 允许考虑重试；实际重试仍受操作语义和预算约束。
     */
    bool retryable_ = false;
    /**
     * @brief User action is required to resolve or continue.
     * zh_CN: 需要用户操作才能处理或继续。
     */
    bool userActionRequired_ = false;
    /**
     * @brief Correlates the error with relevant operation identifiers.
     * zh_CN: 可选的错误关联 ID，不放令牌、临时 URL 或响应内容。
     */
    std::optional<ProviderId>  provider_  = std::nullopt;
    std::optional<SourceId>    source_    = std::nullopt;
    std::optional<OperationId> operation_ = std::nullopt;
    /**
     * en: Allowlisted diagnostic details. Insertion may invalidate iterators and references.
     * zh_CN: 只填允许列表中的字段，不写入原始诊断或凭证。插入可能使迭代器和引用失效。
     */
#if defined(_MSC_VER)
    /* en: MSVC map may allocate on move. Completion callbacks require nonthrowing moves.
     * zh_CN: MSVC 的 map 移动时可能分配内存，完成回调要求移动不抛异常。 */
    std::flat_map<std::string, std::string> safeDetails_;
#else
    std::map<std::string, std::string> safeDetails_;
#endif
};

/**
 * @brief Represents success or a structured service error.
 * zh_CN: 成功时携带 T，失败时携带结构化错误；无载荷成功使用 Result<void>。
 */
template <typename T> using Result = std::expected<T, ServiceError>;

} /* namespace tone_ferry::core::domain */
