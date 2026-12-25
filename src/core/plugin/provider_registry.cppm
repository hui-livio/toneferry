export module ToneFerry.Core.Plugin:ProviderRegistry;

import std;
import :ProviderManifest;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::plugin
{

/** en: Own initialized sessions on the serialized Plugin domain. The loader must verify identity,
 * capabilities and entry methods before registration. A registry only routes within its session type.
 * zh_CN: 在串行 Plugin 域持有已初始化会话。注册前由加载器核实身份、能力和入口方法。
 * 同一注册表只在其会话类型内分派。 */
template <typename Session>
    requires requires(const Session& session) {
        { session.provider_id() } -> std::same_as<const domain::ProviderId&>;
        { session.capabilities() } -> std::same_as<std::span<const ProviderCapability>>;
    }
class ProviderRegistry
{
public:
    /** en: Consume the candidate even on failure. Duplicate IDs never replace an active session.
     * zh_CN: 失败时也接管候选实例。重复 ID 不得替换活动会话。 */
    [[nodiscard]] domain::Result<void> activate(std::unique_ptr<Session> candidate)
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
     * A missing capability returns Unsupported without calling the provider or trying another source.
     * zh_CN: 在 Plugin 域借用至移除，要求操作有效且显式指定来源。
     * 缺少能力返回 Unsupported，不执行音源方法，也不回退其他来源。 */
    [[nodiscard]] domain::Result<Session*> select(const domain::OperationContext& context,
                                                  ProviderCapability              capability) const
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
        if (!std::ranges::contains(found->second->capabilities(), capability))
            return fail(domain::ErrorCode::Unsupported, "plugin.runtime_provider_capability_unsupported");
        return found->second.get();
    }

    /** en: Close admission before returning ownership for shutdown. An absent ID yields null.
     * zh_CN: 先关闭准入，再交还所有权供调用方关停。未注册时返回空指针。 */
    [[nodiscard]] std::unique_ptr<Session> remove(const domain::ProviderId& id)
    {
        auto node{sessions_.extract(id.value())};
        return node ? std::move(node.mapped()) : nullptr;
    }

private:
    std::map<std::string, std::unique_ptr<Session>> sessions_;
};

} /* namespace tone_ferry::core::plugin */
