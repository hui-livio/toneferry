export module ToneFerry.Core.Plugin:ProviderRegistry;

import std;
import :ProviderManifest;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::plugin
{

/** en: A verified provider on the serialized Plugin domain. Only the adapter may hold source-specific host grants.
 * zh_CN: 串行 Plugin 域上的已验签音源。来源专属宿主授权仅由适配器持有。 */
class IProviderSession
{
public:
    /** en: Destroy on Plugin after removal. Call shutdown explicitly for graceful disposal.
     * zh_CN: 移除后在 Plugin 域销毁。正常释放需显式调用 shutdown。 */
    virtual ~IProviderSession() = default;

    /** en: Borrow immutable signed identity until destruction.
     * zh_CN: 借用不可变签名身份至实例销毁。 */
    [[nodiscard]] virtual const domain::ProviderId& provider_id() const noexcept = 0;
    /** en: Borrow the verified capability list until destruction.
     * zh_CN: 借用已验证的能力列表至实例销毁。 */
    [[nodiscard]] virtual std::span<const ProviderCapability> capabilities() const noexcept = 0;
    /** en: Borrow the host-bound page loader for at most one synchronous call before the deadline.
     * Publish only on success while the registration remains current.
     * zh_CN: 截止前同步借用宿主绑定的单页读取器，最多调用一次。仅成功且注册仍有效时发布。 */
    [[nodiscard]] virtual domain::Result<void>
    search(const domain::OperationContext&                                             operation,
           const std::function<domain::Result<void>(const domain::OperationContext&)>& loader) = 0;
    /** en: Report whether the command channel remains open after a call, without probing the worker.
     * zh_CN: 报告调用后命令通道是否仍打开，不探测 Worker。 */
    [[nodiscard]] virtual bool channel_open() const noexcept = 0;
    /** en: Release the instance under the caller's deadline. Failure does not reopen admission.
     * zh_CN: 在调用方截止时间内释放实例，失败也不重新开放准入。 */
    [[nodiscard]] virtual domain::Result<void> shutdown(const domain::OperationContext& operation) = 0;
};

/** en: Copy across domains without retaining the session. A default or retired generation is inactive.
 * zh_CN: 可跨域复制，不延长会话寿命。默认构造或已移除的代次无效。 */
class ProviderGeneration
{
public:
    /** en: Sample registration lifetime only. Authorization still requires selection on Plugin.
     * zh_CN: 仅观察注册有效期，授权仍须在 Plugin 域选取会话。 */
    [[nodiscard]] bool active() const noexcept
    {
        return !token_.expired();
    }

private:
    friend class ProviderRegistry;

    struct Token
    {
    };

    std::weak_ptr<const Token> token_;
};

/** en: Borrow the session on Plugin until removal. Only the generation may cross domains.
 * zh_CN: 仅在 Plugin 域借用会话至移除。只有代次可跨域传递。 */
struct ProviderSelection
{
    IProviderSession&  session_;
    ProviderGeneration generation_;
};

/** en: Own initialized sessions on the serialized Plugin domain. The loader verifies identity,
 * capabilities and entry methods before registration.
 * zh_CN: 在串行 Plugin 域持有已初始化会话。加载器在注册前核实身份、能力和入口方法。 */
class ProviderRegistry
{
public:
    /** en: Consume the candidate even on failure. Duplicate IDs never replace an active session.
     * zh_CN: 失败时也接管候选实例。重复 ID 不得替换活动会话。 */
    [[nodiscard]] domain::Result<void> activate(std::unique_ptr<IProviderSession> candidate)
    {
        if (!candidate || candidate->provider_id().value().empty())
            return std::unexpected{
                domain::ServiceError{.code_        = domain::ErrorCode::InvalidArgument,
                                     .messageKey_  = "plugin.provider_invalid",
                                     .safeDetails_ = {}}
            };
        const auto& id{candidate->provider_id()};
        if (!sessions_.try_emplace(id.value(), std::move(candidate)).second)
            return std::unexpected{
                domain::ServiceError{.code_        = domain::ErrorCode::Conflict,
                                     .messageKey_  = "plugin.provider_already_active",
                                     .provider_    = id,
                                     .safeDetails_ = {}}
            };
        return {};
    }

    /** en: Check membership without probing the worker or authorizing an operation.
     * zh_CN: 仅查询注册状态，不探测 Worker，也不授权调用。 */
    [[nodiscard]] bool contains(const domain::ProviderId& id) const
    {
        return sessions_.contains(id.value());
    }

    /** en: Borrow until removal on Plugin. Require an active operation and an explicit source.
     * A missing capability returns Unsupported. A supplied generation must belong to this registration.
     * Reject stale follow-up requests before invoking any provider.
     * zh_CN: 在 Plugin 域借用至移除，要求操作有效且显式指定来源。
     * 缺少能力返回 Unsupported。传入的代次必须属于本次注册，过期的后续请求在调用音源前拒绝。 */
    [[nodiscard]] domain::Result<ProviderSelection> select(const domain::OperationContext& context,
                                                           ProviderCapability              capability,
                                                           const ProviderGeneration*       expected = nullptr) const
    {
        if (auto active{context.check_active(std::chrono::steady_clock::now())}; !active)
            return std::unexpected{std::move(active.error())};
        const auto fail{[&](domain::ErrorCode code, std::string_view key) {
            return std::unexpected{
                domain::ServiceError{.code_        = code,
                                     .messageKey_  = std::string{key},
                                     .provider_    = context.provider_,
                                     .operation_   = context.operationId_,
                                     .safeDetails_ = {}}
            };
        }};
        if (!context.provider_ || context.provider_->value().empty())
            return fail(domain::ErrorCode::InvalidArgument, "plugin.provider_required");
        const auto found{sessions_.find(context.provider_->value())};
        if (found == sessions_.end())
            return fail(domain::ErrorCode::ProviderUnavailable, "plugin.provider_unavailable");
        ProviderGeneration current;
        current.token_ = found->second.token_;
        /* en: Compare control blocks, not IDs or addresses. Re-registering an ID must never revive old work.
           zh_CN: 比较控制块而非 ID 或对象地址，重新注册同一 ID 不得恢复旧操作。 */
        if (expected &&
            (expected->token_.owner_before(current.token_) || current.token_.owner_before(expected->token_)))
            return fail(domain::ErrorCode::Cancelled, "plugin.provider_generation_expired");
        if (!std::ranges::contains(found->second.session_->capabilities(), capability))
            return fail(domain::ErrorCode::Unsupported, "plugin.runtime_provider_capability_unsupported");
        return ProviderSelection{*found->second.session_, std::move(current)};
    }

    /** en: Close admission before returning ownership for shutdown. An absent ID yields null.
     * zh_CN: 先关闭准入，再交还所有权供调用方关停。未注册时返回空指针。 */
    [[nodiscard]] std::unique_ptr<IProviderSession> remove(const domain::ProviderId& id)
    {
        auto node{sessions_.extract(id.value())};
        return node ? std::move(node.mapped().session_) : nullptr;
    }

private:
    /* en: Keep token allocation out of map insertion to avoid a GCC 16 -O3 false positive
     * about an unrelated std::future state during shared_ptr destruction.
     * zh_CN: 避免令牌分配内联到映射插入路径，防止 GCC 16 在 -O3 下对 shared_ptr 析构
     * 误报无关的 std::future 状态未初始化。 */
    [[gnu::noinline]] static std::shared_ptr<const ProviderGeneration::Token> make_token()
    {
        return std::make_shared<const ProviderGeneration::Token>();
    }

    /* en: Only the entry owns the token. Extraction invalidates all receipts before shutdown starts.
       zh_CN: 只有注册项持有代次令牌。移除后、关停开始前，所有旧回执即失效。 */
    struct Entry
    {
        std::unique_ptr<IProviderSession>                session_;
        std::shared_ptr<const ProviderGeneration::Token> token_{make_token()};
    };

    std::map<std::string, Entry> sessions_;
};

} /* namespace tone_ferry::core::plugin */
