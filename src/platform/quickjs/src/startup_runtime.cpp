module;

#include <quickjs.h>

module ToneFerry.Platform.QuickJS.Worker;

import :Runtime;
import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.QuickJS.Protocol;

namespace tone_ferry::platform::quickjs
{
namespace
{
using namespace runtime_detail;

[[nodiscard]] domain::Result<void> run_startup(Startup& startup, JSContext* context, const SessionIo* session,
                                               LogEvent& finalLog)
{
    RejectionTracker rejections{context};
    const auto       bytes = startup.plan_.entry_bytes();
    const auto       manifest{startup.plan_.manifest()};
    if (auto status = startup.check(); !status)
    {
        return status;
    }
    const JsValue module{context, compile_module(context, *bytes, manifest.entry_.c_str(), startup)};
    if (auto status = check_step(module.get(), startup, "plugin.runtime_compile_failed"); !status)
    {
        return status;
    }

    const JsValue evaluation{context, JS_EvalFunction(context, JS_DupValue(context, module.get()))};
    if (auto status = settle(context, evaluation.get(), startup, rejections, "plugin.runtime_evaluation_failed");
        !status)
    {
        return status;
    }

    auto*         definition = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(module.get()));
    const JsValue exports{context, JS_GetModuleNamespace(context, definition)};
    if (auto status = check_step(exports.get(), startup, "plugin.runtime_exports_unavailable"); !status)
    {
        return status;
    }
    const JsValue provider{context, JS_GetPropertyStr(context, exports.get(), "default")};
    if (auto status = startup.check(); !status)
    {
        return status;
    }
    if (!JS_IsObject(provider.get()))
    {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_provider_missing");
    }
    const JsValue initialize{context, JS_GetPropertyStr(context, provider.get(), "initialize")};
    if (auto status = check_step(initialize.get(), startup, "plugin.runtime_initialize_failed"); !status)
    {
        return status;
    }
    if (!JS_IsFunction(context, initialize.get()))
    {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_initialize_missing");
    }
    LogEvent initialized{};
    if (auto status{call_hook(context, provider.get(), initialize.get(), startup, rejections,
                              "plugin.runtime_initialize_failed", LogEvent::Initialized, initialized)};
        !status)
    {
        return status;
    }
    if (!session)
    {
        return {};
    }
    if (auto status{check_capabilities(context, provider.get(), manifest, startup)}; !status)
    {
        return status;
    }
    /* 在初始化后检查可调用的方法，并在报告就绪前处理属性读取排入的任务。 */
    if (auto status{
            settle_result(context, JS_UNDEFINED, startup, rejections, "plugin.runtime_provider_capability_invalid")};
        !status)
    {
        return status;
    }
    constexpr auto kInterrupted{"plugin.runtime_worker_session_interrupted"};
    auto           ready{detail::encode_reply({})};
    ready.log_                 = initialized;
    ready.providerVersionSize_ = static_cast<std::uint32_t>(manifest.version_.size());
    if (!write_message(*session, ready) ||
        !session->write_(std::as_bytes(std::span{manifest.version_.data(), manifest.version_.size()})))
    {
        return startup.fail(domain::ErrorCode::PluginFailure, kInterrupted);
    }
    for (;;)
    {
        SessionCommand command{};
        if (!read_message(*session, command))
        {
            return startup.fail(domain::ErrorCode::PluginFailure, kInterrupted);
        }
        if (command == SessionCommand::Shutdown)
        {
            break;
        }
        const bool importing{command == SessionCommand::ImportLocal};
        const bool lyrics{command == SessionCommand::GetLyrics};
        const bool searching{command == SessionCommand::Search};
        if (!importing && !lyrics && !searching && command != SessionCommand::ResolvePlayback)
        {
            return startup.fail(domain::ErrorCode::PluginFailure, kInterrupted);
        }
        MediaTicket  ticket{};
        std::uint8_t storageFlags{};
        if (!read_message(*session, ticket) || !read_message(*session, storageFlags) ||
            (storageFlags != 0 && storageFlags != detail::kStorageRead &&
             storageFlags != (detail::kStorageRead | detail::kStorageWrite)))
        {
            return startup.fail(domain::ErrorCode::PluginFailure, kInterrupted);
        }
        startup.pollsRemaining_ = kInterruptLimit;
        startup.jobsRemaining_  = kJobLimit;
        const auto capability{importing   ? plugin::ProviderCapability::ImportLocal
                              : searching ? plugin::ProviderCapability::Search
                              : lyrics    ? plugin::ProviderCapability::Lyrics
                                          : plugin::ProviderCapability::Playback};
        const bool allowed{startup.plan_.host_grants().localMedia_ &&
                           std::ranges::find(manifest.capabilities_, capability) != manifest.capabilities_.end()};
        LogEvent   event{};
        auto result{allowed ? call_media(context, provider.get(), command, ticket, *session,
                                         startup.plan_.host_grants().storage_ ? storageFlags : 0, startup, rejections,
                                         event)
                            : domain::Result<void>{startup.fail(domain::ErrorCode::Unsupported,
                                                                "plugin.runtime_provider_capability_unsupported")}};
        if (!write_message(*session, ProviderEvent::Complete))
        {
            return startup.fail(domain::ErrorCode::PluginFailure, kInterrupted);
        }
        if (allowed && !result)
        {
            return result;
        }
        auto reply{detail::encode_reply(result)};
        reply.log_ = event;
        if (!write_message(*session, reply))
        {
            return startup.fail(domain::ErrorCode::PluginFailure, kInterrupted);
        }
    }

    /* dispose 是独立的生命周期调用，拥有自己的指令与微任务预算。 */
    startup.pollsRemaining_ = kInterruptLimit;
    startup.jobsRemaining_  = kJobLimit;
    constexpr auto kDisposeFailure{"plugin.runtime_dispose_failed"};
    const JsValue  dispose{context, JS_GetPropertyStr(context, provider.get(), "dispose")};
    if (auto status{check_step(dispose.get(), startup, kDisposeFailure)}; !status)
    {
        return status;
    }
    if (JS_IsUndefined(dispose.get()))
    {
        /* 读取钩子可能触发 getter，仍要处理由它排入的任务。 */
        return settle_result(context, JS_UNDEFINED, startup, rejections, kDisposeFailure);
    }
    if (!JS_IsFunction(context, dispose.get()))
    {
        return startup.fail(domain::ErrorCode::PluginFailure, kDisposeFailure);
    }
    return call_hook(context, provider.get(), dispose.get(), startup, rejections, kDisposeFailure, LogEvent::Disposed,
                     finalLog);
}

[[nodiscard]] domain::Result<void> run_with_runtime(Startup& startup, const SessionIo* session, LogEvent& finalLog)
{
    const std::unique_ptr<JSRuntime, decltype(&JS_FreeRuntime)> runtime{
        JS_NewRuntime2(&HeapBudget::kFunctions, &startup.heap_), &JS_FreeRuntime};
    if (auto status = startup.check(); !status)
    {
        return status;
    }
    if (!runtime)
    {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_create_failed");
    }
    JS_SetMaxStackSize(runtime.get(), kStackLimit);
    JS_SetRuntimeOpaque(runtime.get(), &startup);
    JS_SetCanBlock(runtime.get(), false);
    JS_SetInterruptHandler(runtime.get(), &interrupt, &startup);
    JS_SetModuleLoaderFunc2(runtime.get(), &normalize_module, &load_module, &deny_import_attributes, &startup);
    JS_SetDynamicImportFunc(runtime.get(), &deny_dynamic_import, &startup);

    const std::unique_ptr<JSContext, decltype(&JS_FreeContext)> context{JS_NewContext(runtime.get()), &JS_FreeContext};
    if (auto status = startup.check(); !status)
    {
        return status;
    }
    if (!context)
    {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_context_failed");
    }
    return run_startup(startup, context.get(), session, finalLog);
}

} /* namespace */

detail::StartupReply detail::encode_reply(const domain::Result<void>& status) noexcept
{
    StartupReply reply{.version_ = kStartupProtocolVersion, .status_ = StartupStatus::Ok};
    if (status)
    {
        return reply;
    }
    using enum domain::ErrorCode;
    switch (status.error().code_)
    {
    case IntegrityFailure:
        reply.status_ = StartupStatus::IntegrityFailure;
        break;
    case Unsupported:
        reply.status_ = StartupStatus::Unsupported;
        break;
    case Forbidden:
        reply.status_ = StartupStatus::Forbidden;
        break;
    case InvalidState:
        reply.status_ = StartupStatus::InvalidState;
        break;
    default:
        reply.status_ = StartupStatus::PluginFailure;
        break;
    }
    const std::string_view key{status.error().messageKey_};
    std::ranges::copy(key.size() < reply.messageKey_.size() ? key : "plugin.runtime_worker_reply_invalid",
                      reply.messageKey_.begin());
    return reply;
}

domain::Result<void> detail::run_official_plugin(std::vector<std::byte>          archive,
                                                 const plugin::Ed25519PublicKey& officialKey, const SessionIo* session,
                                                 LogEvent& finalLog)
{
    auto verified{plugin::verify_official_local_plugin(archive, officialKey)};
    /* 验签结果已拥有载荷，长期会话无需保留原 ZIP 缓冲区。 */
    std::vector<std::byte>{}.swap(archive);
    if (!verified)
    {
        return std::unexpected(std::move(verified.error()));
    }
    auto plan = plugin::prepare_official_local_plugin(std::move(*verified), JS_GetVersion());
    if (!plan)
    {
        return std::unexpected(std::move(plan.error()));
    }

    Startup startup{.plan_ = *plan};
    auto    result{run_with_runtime(startup, session, finalLog)};
    if (!result)
    {
        return result;
    }
    /* 引擎释放也可能触发分配，销毁后再检查堆配额。 */
    return startup.check();
}

} /* namespace tone_ferry::platform::quickjs */
