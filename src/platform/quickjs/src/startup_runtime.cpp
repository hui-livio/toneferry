module;

#include <quickjs.h>

module ToneFerry.Platform.QuickJS.Worker;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;

namespace tone_ferry::platform::quickjs
{
namespace
{

namespace domain = core::domain;
namespace plugin = core::plugin;

static_assert(QJS_VERSION_MAJOR == 0 && QJS_VERSION_MINOR == 18 && QJS_VERSION_PATCH == 0 &&
                  std::string_view{QJS_VERSION_SUFFIX}.empty(),
              "ToneFerry requires the QuickJS-NG 0.18.0 headers");

constexpr std::size_t kKibibyte       = 1024;
constexpr std::size_t kHeapLimit      = 64 * kKibibyte * kKibibyte;
constexpr std::size_t kStackLimit     = 512 * kKibibyte;
constexpr std::size_t kInterruptLimit = 512;
constexpr std::size_t kJobLimit       = 4096;
constexpr std::size_t kRejectionLimit = 256;

// Account for the backing allocations QuickJS requests, including whole engine arenas.
// JS_SetMemoryLimit would reject before reaching these callbacks, losing the reason for the failure.
class HeapBudget
{
public:
    [[nodiscard]] bool exceeded() const noexcept
    {
        return exceeded_;
    }

    static const JSMallocFunctions kFunctions;

private:
    struct alignas(std::max_align_t) Block
    {
        std::size_t size_;  // Payload size requested by QuickJS, not libc's padded usable size.
    };

    static Block* block_for(void* ptr) noexcept
    {
        return static_cast<Block*>(ptr) - 1;
    }

    [[nodiscard]] bool fits(std::size_t size, std::size_t replaced = 0) noexcept
    {
        const auto remaining = kHeapLimit - (used_ - replaced);
        if (remaining < sizeof(Block) || size > remaining - sizeof(Block))
        {
            exceeded_ = true;  // Sticky even if JS catches the exception. Allow small cleanup allocations.
            return false;
        }
        return true;
    }

    [[nodiscard]] void* allocate(std::size_t size, bool zeroFill) noexcept
    {
        if (!fits(size))
        {
            return nullptr;
        }
        const auto total = sizeof(Block) + size;
        auto*      block = static_cast<Block*>(zeroFill ? std::calloc(1, total) : std::malloc(total));
        if (block == nullptr)
        {
            return nullptr;  // System allocation failure, not a quota rejection.
        }
        block->size_  = size;
        used_        += total;
        return block + 1;
    }

    static void* calloc(void* opaque, std::size_t count, std::size_t size) noexcept
    {
        auto& budget = *static_cast<HeapBudget*>(opaque);
        if (size != 0 && count > kHeapLimit / size)
        {
            budget.exceeded_ = true;
            return nullptr;
        }
        return budget.allocate(count * size, true);
    }

    static void* malloc(void* opaque, std::size_t size) noexcept
    {
        return static_cast<HeapBudget*>(opaque)->allocate(size, false);
    }

    static void free(void* opaque, void* ptr) noexcept
    {
        if (ptr == nullptr)
        {
            return;
        }
        auto& budget  = *static_cast<HeapBudget*>(opaque);
        auto* block   = block_for(ptr);
        budget.used_ -= sizeof(Block) + block->size_;
        std::free(block);
    }

    static void* realloc(void* opaque, void* ptr, std::size_t size) noexcept
    {
        if (ptr == nullptr)
        {
            return malloc(opaque, size);
        }
        if (size == 0)
        {
            free(opaque, ptr);
            return nullptr;
        }
        auto&      budget   = *static_cast<HeapBudget*>(opaque);
        auto*      block    = block_for(ptr);
        const auto replaced = sizeof(Block) + block->size_;
        if (!budget.fits(size, replaced))
        {
            return nullptr;
        }
        const auto total = sizeof(Block) + size;
        auto*      next  = static_cast<Block*>(std::realloc(block, total));
        if (next == nullptr)
        {
            return nullptr;  // The original allocation and its charge are still live.
        }
        next->size_  = size;
        budget.used_ = budget.used_ - replaced + total;
        return next + 1;
    }

    static std::size_t usable_size(const void* ptr) noexcept
    {
        return ptr == nullptr ? 0 : (static_cast<const Block*>(ptr) - 1)->size_;
    }

    std::size_t used_     = 0;
    bool        exceeded_ = false;
};

const JSMallocFunctions HeapBudget::kFunctions{&calloc, &malloc, &free, &realloc, &usable_size};

class JsValue
{
public:
    JsValue(JSContext* context, JSValue value) : context_(context), value_(value)
    {
    }

    JsValue(const JsValue&)            = delete;
    JsValue& operator=(const JsValue&) = delete;

    ~JsValue()
    {
        JS_FreeValue(context_, value_);
    }

    [[nodiscard]] JSValue get() const noexcept
    {
        return value_;
    }

private:
    JSContext* context_;
    JSValue    value_;
};

// Keep rejected promises alive until handled so an engine object address cannot be reused.
class RejectionTracker
{
public:
    explicit RejectionTracker(JSContext* context) : context_(context)
    {
        JS_SetHostPromiseRejectionTracker(JS_GetRuntime(context_), &RejectionTracker::changed, this);
    }

    RejectionTracker(const RejectionTracker&)            = delete;
    RejectionTracker& operator=(const RejectionTracker&) = delete;

    ~RejectionTracker()
    {
        JS_SetHostPromiseRejectionTracker(JS_GetRuntime(context_), nullptr, nullptr);
        for (std::size_t i = 0; i < count_; ++i)
        {
            JS_FreeValue(context_, pending_[i]);
        }
    }

    [[nodiscard]] bool overflowed() const noexcept
    {
        return overflowed_;
    }

    [[nodiscard]] bool has_unhandled() const noexcept
    {
        return count_ != 0;
    }

private:
    static void changed(JSContext* context, JSValueConst promise, JSValueConst /*reason*/, bool handled,
                        void* opaque) noexcept
    {
        auto& self = *static_cast<RejectionTracker*>(opaque);
        for (std::size_t i = 0; i < self.count_; ++i)
        {
            if (JS_VALUE_GET_PTR(self.pending_[i]) == JS_VALUE_GET_PTR(promise))
            {
                if (handled)
                {
                    const auto removed = self.pending_[i];
                    self.pending_[i]   = self.pending_[--self.count_];
                    JS_FreeValue(context, removed);
                }
                return;
            }
        }
        if (handled)
        {
            return;
        }
        if (self.count_ == self.pending_.size())
        {
            self.overflowed_ = true;
            return;
        }
        self.pending_[self.count_++] = JS_DupValue(context, promise);
    }

    JSContext*                           context_;
    std::array<JSValue, kRejectionLimit> pending_{};
    std::size_t                          count_      = 0;
    bool                                 overflowed_ = false;
};

struct CallLog;

struct Startup
{
    const plugin::OfficialLocalPluginLoadPlan& plan_;
    HeapBudget                                 heap_{};
    std::size_t                                pollsRemaining_ = kInterruptLimit;
    std::size_t                                jobsRemaining_  = kJobLimit;
    bool                                       deniedImport_   = false;
    CallLog*                                   activeLog_{};

    [[nodiscard]] std::unexpected<domain::ServiceError> fail(domain::ErrorCode code, const char* key) const
    {
        return std::unexpected(domain::ServiceError{
            .code_        = code,
            .messageKey_  = key,
            .safeDetails_ = {},
        });
    }

    [[nodiscard]] domain::Result<void> check() const
    {
        if (heap_.exceeded())
        {
            return fail(domain::ErrorCode::PluginFailure, "plugin.runtime_heap_budget_exceeded");
        }
        if (pollsRemaining_ == 0)
        {
            return fail(domain::ErrorCode::PluginFailure, "plugin.runtime_interrupt_budget_exceeded");
        }
        if (deniedImport_)
        {
            return fail(domain::ErrorCode::Forbidden, "plugin.runtime_import_denied");
        }
        return {};
    }
};

int interrupt(JSContext* /*context*/, void* opaque) noexcept
{
    auto& startup = *static_cast<Startup*>(opaque);
    if (startup.pollsRemaining_ > 0)
    {
        --startup.pollsRemaining_;
    }
    return (startup.heap_.exceeded() || startup.pollsRemaining_ == 0) ? 1 : 0;
}

void deny_import(JSContext* context, Startup& startup) noexcept
{
    startup.deniedImport_ = true;
    JS_ThrowReferenceError(context, "Import is not permitted");
}

// QuickJS-NG 0.18.0 passes module specifiers as C strings, without their lengths.
// Conservatively reject raw NUL and NUL-producing escape spellings anywhere in module source,
// rather than trying to identify import strings with a second JavaScript parser.
[[nodiscard]] bool may_produce_nul(std::string_view source) noexcept
{
    if (source.contains('\0'))
    {
        return true;
    }
    for (auto slash = source.find('\\'); slash != std::string_view::npos; slash = source.find('\\'))
    {
        source.remove_prefix(slash + 1);
        if (source.starts_with('0') || source.starts_with("x00") || source.starts_with("u0000"))
        {
            return true;
        }
        if (source.starts_with("u{"))
        {
            constexpr std::size_t kDigitsStart = std::string_view{"u{"}.size();
            const auto            end          = source.find_first_not_of('0', kDigitsStart);
            if (end != std::string_view::npos && end > kDigitsStart && source[end] == '}')
            {
                return true;
            }
        }
        if (source.starts_with('\\'))
        {
            source.remove_prefix(1);  // Escaped backslash, not another escape introducer.
        }
    }
    return false;
}

[[nodiscard]] JSValue compile_module(JSContext* context, const std::string& source, const char* path,
                                     Startup& startup) noexcept
{
    if (may_produce_nul(source))
    {
        deny_import(context, startup);
        return JS_EXCEPTION;
    }
    return JS_Eval(context, source.c_str(), source.size(), path, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
}

char* normalize_module(JSContext* context, const char* importer, const char* specifier, void* opaque) noexcept
{
    auto&                  startup = *static_cast<Startup*>(opaque);
    const std::string_view from{importer};
    const std::string_view request{specifier};
    if (!request.starts_with("./") || (!request.ends_with(".js") && !request.ends_with(".mjs")))
    {
        deny_import(context, startup);
        return nullptr;
    }
    const auto slash = from.rfind('/');
    const auto base  = slash == std::string_view::npos ? std::string_view{} : from.substr(0, slash + 1);
    const auto name  = request.substr(2);  // No normalization of dot segments or percent escapes.
    const auto size  = base.size() + name.size();
    auto*      path  = static_cast<char*>(js_malloc(context, size + 1));
    if (path == nullptr)
    {
        return nullptr;
    }
    if (!base.empty())
    {
        std::memcpy(path, base.data(), base.size());
    }
    std::memcpy(path + base.size(), name.data(), name.size());
    path[size] = '\0';
    // Only paths recorded in the validated bundle can resolve; there is no filesystem fallback.
    if (!startup.plan_.file(std::string_view{path, size}))
    {
        js_free(context, path);
        deny_import(context, startup);
        return nullptr;
    }
    return path;
}

JSModuleDef* load_module(JSContext* context, const char* path, void* opaque, JSValueConst /*attributes*/) noexcept
{
    auto&      startup = *static_cast<Startup*>(opaque);
    const auto bytes   = startup.plan_.file(path);
    if (!bytes)
    {
        deny_import(context, startup);
        return nullptr;
    }
    const JsValue module{context, compile_module(context, *bytes, path, startup)};
    if (JS_IsException(module.get()))
    {
        return nullptr;
    }
    // The context keeps the module definition in its loaded-module list.
    return static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(module.get()));
}

// QuickJS treats a static `with {}` as no attributes and does not call this checker for it.
int deny_import_attributes(JSContext* context, void* opaque, JSValueConst /*attributes*/) noexcept
{
    deny_import(context, *static_cast<Startup*>(opaque));
    return -1;
}

void deny_dynamic_import(JSContext* context, const char* /*importer*/, const char* /*specifier*/, JSValue token,
                         JSValueConst /*attributes*/, void* opaque) noexcept
{
    deny_import(context, *static_cast<Startup*>(opaque));
    // QuickJS transfers the token to the callback; this call consumes it and the exception.
    static_cast<void>(JS_FinishDynamicImport(context, token, JS_EXCEPTION, JS_GetException(context)));
}

[[nodiscard]] domain::Result<void> check_step(JSValue value, const Startup& startup, const char* failure)
{
    if (auto status = startup.check(); !status)
    {
        return status;
    }
    if (JS_IsException(value))
    {
        return startup.fail(domain::ErrorCode::PluginFailure, failure);
    }
    return {};
}

[[nodiscard]] domain::Result<void> settle(JSContext* context, JSValue value, Startup& startup,
                                          const RejectionTracker& rejections, const char* failure)
{
    auto* runtime = JS_GetRuntime(context);
    for (;;)
    {
        if (auto status = check_step(value, startup, failure); !status)
        {
            return status;
        }
        if (rejections.overflowed())
        {
            return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_rejection_budget_exceeded");
        }
        const auto state = JS_PromiseState(context, value);
        if (state == JS_PROMISE_REJECTED)
        {
            // Do not stringify JavaScript exceptions (it can execute plugin code or disclose data).
            return startup.fail(domain::ErrorCode::PluginFailure, failure);
        }
        if (state == JS_PROMISE_NOT_A_PROMISE)
        {
            return startup.fail(domain::ErrorCode::PluginFailure, failure);
        }
        // Even a fulfilled promise can leave a dynamic-import job waiting for the policy callback.
        if (!JS_IsJobPending(runtime))
        {
            if (state == JS_PROMISE_PENDING)
            {
                return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_promise_unsettled");
            }
            return {};
        }
        if (startup.jobsRemaining_ == 0)
        {
            return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_job_budget_exceeded");
        }
        --startup.jobsRemaining_;
        JSContext* jobContext = nullptr;
        if (JS_ExecutePendingJob(runtime, &jobContext) < 0)
        {
            if (auto status = startup.check(); !status)
            {
                return status;
            }
            return startup.fail(domain::ErrorCode::PluginFailure, failure);
        }
    }
}

[[nodiscard]] domain::Result<void> settle_result(JSContext* context, JSValue result, Startup& startup,
                                                 const RejectionTracker& rejections, const char* failure)
{
    if (auto status{check_step(result, startup, failure)}; !status)
    {
        return status;
    }
    /* 使用引擎的 Promise 解析器，统一处理同步结果、Promise 和 thenable。 */
    const JsValue promise{context, JS_NewSettledPromise(context, false, result)};
    if (auto status{settle(context, promise.get(), startup, rejections, failure)}; !status)
    {
        return status;
    }
    if (rejections.has_unhandled())
    {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_unhandled_rejection");
    }
    return {};
}

using detail::LogEvent;

struct CallLog
{
    CallLog(JSContext* context, Startup& startup, LogEvent allowed, LogEvent& event)
        : startup_{startup}, allowed_{allowed}, event_{event}, token_{context, JS_NewObjectProto(context, JS_NULL)}
    {
        startup_.activeLog_ = this;
    }

    CallLog(const CallLog&)            = delete;
    CallLog& operator=(const CallLog&) = delete;

    ~CallLog()
    {
        startup_.activeLog_ = nullptr;
    }

    bool attach(JSContext* context, JSValue argument) const
    {
        if (!startup_.plan_.host_grants().logger_)
        {
            return true;
        }
        const JsValue logger{context, JS_NewObjectProto(context, JS_NULL)};
        auto          token{token_.get()};
        if (JS_IsException(logger.get()) || JS_IsException(token))
        {
            return false;
        }
        const auto info{JS_NewCFunctionData(context, &CallLog::info, 1, 0, 1, &token)};
        return !JS_IsException(info) &&
               JS_DefinePropertyValueStr(context, logger.get(), "info", info, JS_PROP_ENUMERABLE) >= 0 &&
               JS_PreventExtensions(context, logger.get()) >= 0 &&
               JS_DefinePropertyValueStr(context, argument, "logger", JS_DupValue(context, logger.get()),
                                         JS_PROP_ENUMERABLE) >= 0;
    }

private:
    static JSValue info(JSContext* context, JSValueConst, int count, JSValueConst* args, int,
                        JSValueConst* data) noexcept
    {
        auto& startup{*static_cast<Startup*>(JS_GetRuntimeOpaque(JS_GetRuntime(context)))};
        auto* log{startup.activeLog_};
        if (!log || log->event_ != LogEvent::None || count != 1 || !JS_IsString(args[0]) ||
            !JS_IsStrictEqual(context, data[0], log->token_.get()))
        {
            return JS_UNDEFINED;
        }
        const auto    name{detail::log_name(log->allowed_)};
        const JsValue expected{context, JS_NewStringLen(context, name.data(), name.size())};
        if (JS_IsException(expected.get()))
        {
            return JS_EXCEPTION;
        }
        if (JS_IsStrictEqual(context, args[0], expected.get()))
        {
            log->event_ = log->allowed_;
        }
        return JS_UNDEFINED;
    }

    Startup&  startup_;
    LogEvent  allowed_;
    LogEvent& event_;
    JsValue   token_;
};

[[nodiscard]] domain::Result<void> call_hook(JSContext* context, JSValue provider, JSValue hook, Startup& startup,
                                             const RejectionTracker& rejections, const char* failure, LogEvent allowed,
                                             LogEvent& event)
{
    const CallLog log{context, startup, allowed, event};
    const JsValue argument{context, JS_NewObjectProto(context, JS_NULL)};
    const bool    contextReady{!JS_IsException(argument.get()) && log.attach(context, argument.get()) &&
                               JS_PreventExtensions(context, argument.get()) >= 0};
    if (auto status{startup.check()}; !status)
    {
        return status;
    }
    if (!contextReady)
    {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_context_failed");
    }
    JSValue       value{argument.get()};
    const JsValue result{context, JS_Call(context, hook, provider, 1, &value)};
    return settle_result(context, result.get(), startup, rejections, failure);
}

[[nodiscard]] domain::Result<void> check_capabilities(JSContext* context, JSValue provider,
                                                      const plugin::ProviderManifest& manifest, const Startup& startup)
{
    using enum plugin::ProviderCapability;
    constexpr std::array kMethods{
        std::pair{ImportLocal, "importLocal"    },
        std::pair{Search,      "search"         },
        std::pair{TrackDetail, "getTrackDetail" },
        std::pair{Playback,    "resolvePlayback"},
        std::pair{Lyrics,      "getLyrics"      },
    };
    for (const auto capability : manifest.capabilities_)
    {
        const auto method{std::ranges::find(kMethods, capability, &decltype(kMethods)::value_type::first)};
        if (method == kMethods.end())
        {
            return startup.fail(domain::ErrorCode::Unsupported, "plugin.runtime_provider_capability_unsupported");
        }
        const JsValue value{context, JS_GetPropertyStr(context, provider, method->second)};
        if (auto status{check_step(value.get(), startup, "plugin.runtime_provider_capability_invalid")}; !status)
        {
            return status;
        }
        if (!JS_IsFunction(context, value.get()))
        {
            return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_provider_capability_missing");
        }
    }
    return {};
}

using detail::MediaReply;
using detail::MediaTicket;
using detail::ProviderEvent;
using detail::SessionCommand;
using detail::SessionIo;

template <typename T> bool read_message(const SessionIo& io, T& message) noexcept
{
    return io.read_(std::as_writable_bytes(std::span{&message, 1}));
}

template <typename T> bool write_message(const SessionIo& io, const T& message) noexcept
{
    return io.write_(std::as_bytes(std::span{&message, 1}));
}

template <std::size_t Size> std::string_view wire_text(const std::array<char, Size>& text) noexcept
{
    const auto end{std::ranges::find(text, '\0')};
    return {text.data(), static_cast<std::size_t>(end - text.begin())};
}

enum class StorageMethod
{
    Get,
    Set,
    Remove,
    Batch
};

enum class StorageFailure
{
    Invalid,
    Limit,
    JsException
};

struct StorageAtom
{
    JSContext* context_;
    JSAtom     atom_;

    StorageAtom(JSContext* context, JSAtom atom) : context_{context}, atom_{atom}
    {
        if (!atom_)
            throw StorageFailure::JsException;
    }

    StorageAtom(const StorageAtom&)            = delete;
    StorageAtom& operator=(const StorageAtom&) = delete;

    ~StorageAtom()
    {
        JS_FreeAtom(context_, atom_);
    }
};

struct OwnKeys
{
    JSContext*      context_;
    JSPropertyEnum* keys_{};
    std::uint32_t   size_{};

    OwnKeys(JSContext* context, JSValue object) : context_{context}
    {
        if (JS_GetOwnPropertyNames(context, &keys_, &size_, object,
                                   JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_PRIVATE_MASK) < 0)
            throw StorageFailure::JsException;
    }

    OwnKeys(const OwnKeys&)            = delete;
    OwnKeys& operator=(const OwnKeys&) = delete;

    ~OwnKeys()
    {
        JS_FreePropertyEnum(context_, keys_, size_);
    }
};

JSValue own_data(JSContext* context, JSValue object, JSAtom atom)
{
    JSPropertyDescriptor desc{};
    const int            found{JS_GetOwnProperty(context, &desc, object, atom)};
    if (found != 1)
        throw found < 0 ? StorageFailure::JsException : StorageFailure::Invalid;
    JS_FreeValue(context, desc.getter);
    JS_FreeValue(context, desc.setter);
    if ((desc.flags & (JS_PROP_ENUMERABLE | JS_PROP_GETSET)) != JS_PROP_ENUMERABLE)
    {
        JS_FreeValue(context, desc.value);
        throw StorageFailure::Invalid;
    }
    return desc.value;
}

/* en: Accept null, booleans, finite numbers, strings, dense arrays and plain records up to 64 containers deep.
 * Inspect every own key and reject accessors, hidden/symbol fields and exotic objects rather than dropping data.
 * zh_CN: 支持 null、布尔值、有限数、字符串及最多 64 层的稠密数组和普通记录。检查全部自有键，拒绝访问器、隐藏或符号字段和特殊对象，绝不静默丢弃。 */
struct StorageEncoder
{
    JSContext* context_;
    JSClassID  recordClass_;
    JSValue    ticket_;
    JSValue    playbackAlias_;

    void container(JSValue value, bool array) const
    {
        if (array ? !JS_IsArray(value) : JS_GetClassID(value) != recordClass_)
            throw StorageFailure::Invalid;
        const JsValue proto{context_, JS_GetPrototype(context_, value)};
        const JsValue standard{context_, JS_GetClassProto(context_, JS_GetClassID(value))};
        if (!JS_IsNull(proto.get()) && !JS_IsStrictEqual(context_, proto.get(), standard.get()))
            throw StorageFailure::Invalid;
    }

    std::uint32_t length(JSValue array, std::uint32_t limit) const
    {
        container(array, true);
        std::int64_t size{};
        if (JS_GetLength(context_, array, &size) < 0)
            throw StorageFailure::JsException;
        if (size < 0 || size > limit)
            throw StorageFailure::Limit;
        return static_cast<std::uint32_t>(size);
    }

    void append_text(std::string& output, JSValue value, std::size_t limit, bool quote) const
    {
        if (!JS_IsString(value))
            throw StorageFailure::Invalid;
        if (JS_IsStrictEqual(context_, value, ticket_) || JS_IsStrictEqual(context_, value, playbackAlias_))
            throw StorageFailure::Invalid;
        std::int64_t units{};
        if (JS_GetLength(context_, value, &units) < 0)
            throw StorageFailure::JsException;
        if (static_cast<std::size_t>(units) > limit - output.size())
            throw StorageFailure::Limit;
        const JsValue text{context_, quote ? JS_JSONStringify(context_, value, JS_UNDEFINED, JS_UNDEFINED)
                                           : JS_DupValue(context_, value)};
        if (JS_IsException(text.get()))
            throw StorageFailure::JsException;
        std::size_t                                       size{};
        const auto                                        free{[this](const char* p) { JS_FreeCString(context_, p); }};
        const std::unique_ptr<const char, decltype(free)> bytes{JS_ToCStringLen(context_, &size, text.get()), free};
        if (!bytes)
            throw StorageFailure::JsException;
        if (size > limit - output.size())
            throw StorageFailure::Limit;
        output.append(bytes.get(), size);
    }

    /* en: Emit JSON syntax ourselves; only primitives go through engine formatting. No toJSON lookup on objects,
     * no dropped values, and the depth/byte bounds also stop cycles and exponentially expanding shared subtrees.
     * zh_CN: 直接输出 JSON 结构，仅由引擎格式化原始值。不查找对象 toJSON、不丢弃值；深度和字节限制也可阻断环和指数展开。 */
    void json(std::string& out, JSValue value, std::uint32_t limit, unsigned depth = 0) const
    {
        const auto put{[&](char c) {
            if (out.size() >= limit)
                throw StorageFailure::Limit;
            out.push_back(c);
        }};
        if (JS_IsString(value))
            return append_text(out, value, limit, true);
        if (!JS_IsObject(value))
        {
            double number{};
            if (!JS_IsNull(value) && !JS_IsBool(value) &&
                !(JS_IsNumber(value) && JS_ToFloat64(context_, &number, value) == 0 && std::isfinite(number)))
                throw StorageFailure::Invalid;
            const JsValue text{context_, JS_ToString(context_, value)};
            if (JS_IsException(text.get()))
                throw StorageFailure::JsException;
            return append_text(out, text.get(), limit, false);
        }
        if (depth >= 64)
            throw StorageFailure::Limit;
        const bool array{JS_IsArray(value)};
        if (!array)
            container(value, false);
        put(array ? '[' : '{');
        const auto    arraySize{array ? length(value, limit) : 0};
        const OwnKeys keys{context_, value};
        const auto    size{array ? arraySize : keys.size_};
        if (array && keys.size_ != size + 1)
            throw StorageFailure::Invalid;
        for (std::uint32_t i{}; i < size; ++i)
        {
            if (i)
                put(',');
            const auto atom{keys.keys_[i].atom};
            if (array)
            {
                const StorageAtom expected{context_, JS_NewAtomUInt32(context_, i)};
                if (atom != expected.atom_)
                    throw StorageFailure::Invalid;
            }
            else
            {
                const JsValue name{context_, JS_AtomToValue(context_, atom)};
                if (JS_IsException(name.get()))
                    throw StorageFailure::JsException;
                append_text(out, name.get(), limit, true);
                put(':');
            }
            const JsValue child{context_, own_data(context_, value, atom)};
            json(out, child.get(), limit, depth + 1);
        }
        put(array ? ']' : '}');
    }
};

struct MediaCall
{
    const SessionIo& io_;
    JSValue          ticket_;
    bool             importing_;
    JSClassID        recordClass_{};
    bool             called_{};
    bool             failed_{};
    MediaReply       reply_{};
    JSValue          denied_{JS_UNDEFINED};

    static JSValue invoke(JSContext* context, JSValueConst, int count, JSValueConst* args, int,
                          JSValueConst* data) noexcept
    {
        auto* call{static_cast<MediaCall*>(JS_GetContextOpaque(context))};
        if (!call || call->called_ || count != 1 || !JS_IsString(args[0]) ||
            !JS_IsStrictEqual(context, args[0], data[0]) || !JS_IsStrictEqual(context, data[0], call->ticket_))
        {
            return JS_ThrowTypeError(context, "Invalid local media reference");
        }
        call->called_ = true;
        if (!write_message(call->io_, ProviderEvent::HostCall) || !read_message(call->io_, call->reply_) ||
            call->reply_.titleSize_ > call->reply_.title_.size() || call->reply_.ok_ > 1)
        {
            call->failed_ = true;
            return JS_ThrowInternalError(context, "Local media service unavailable");
        }
        const JsValue result{context, call->make_reply(context)};
        return JS_IsException(result.get()) ? JS_EXCEPTION : JS_NewSettledPromise(context, false, result.get());
    }

    static JSValue storage_apply(JSContext* context, JSValueConst, int count, JSValueConst* args, int magic,
                                 JSValueConst* data) noexcept
    try
    {
        auto*      call{static_cast<MediaCall*>(JS_GetContextOpaque(context))};
        const auto method{static_cast<StorageMethod>(magic)};
        if (!call || !JS_IsStrictEqual(context, data[0], call->ticket_) ||
            count != (method == StorageMethod::Set ? 2 : 1))
            return JS_ThrowTypeError(context, "Invalid storage request");
        const JsValue alias{context,
                            !call->importing_ && call->reply_.ok_
                                ? JS_NewStringLen(context, call->reply_.value_.data(), call->reply_.value_.size())
                                : JS_UNDEFINED};
        if (JS_IsException(alias.get()))
            return JS_EXCEPTION;
        const StorageEncoder encoder{context, call->recordClass_, call->ticket_, alias.get()};

        struct Change
        {
            std::string key_;
            std::string json_;
        };

        std::vector<Change> changes;
        auto                remaining{detail::kStorageBatchBytes};
        const auto          stage{[&](JSValue key, JSValue value, bool set) {
            auto& change{changes.emplace_back()};
            encoder.append_text(change.key_, key, std::min(remaining, detail::kStorageKeyMax), false);
            remaining -= static_cast<std::uint32_t>(change.key_.size());
            if (set)
            {
                encoder.json(change.json_, value, std::min(remaining, detail::kStorageValueMax));
                remaining -= static_cast<std::uint32_t>(change.json_.size());
            }
        }};
        if (method == StorageMethod::Batch)
        {
            const auto    size{encoder.length(args[0], detail::kStorageBatchMax)};
            const OwnKeys indices{context, args[0]};
            if (indices.size_ != size + 1)
                throw StorageFailure::Invalid;
            changes.reserve(size);
            for (std::uint32_t i{}; i < size; ++i)
            {
                const StorageAtom atom{context, JS_NewAtomUInt32(context, i)};
                if (indices.keys_[i].atom != atom.atom_)
                    throw StorageFailure::Invalid;
                const JsValue op{context, own_data(context, args[0], atom.atom_)};
                encoder.container(op.get(), false);
                const auto    field{[&](const char* name) {
                    const StorageAtom prop{context, JS_NewAtom(context, name)};
                    return own_data(context, op.get(), prop.atom_);
                }};
                const JsValue kind{context, field("op")};
                const bool    set{matches(context, kind.get(), "set")};
                if (!set && !matches(context, kind.get(), "remove"))
                    throw StorageFailure::Invalid;
                if (OwnKeys{context, op.get()}.size_ != (set ? 3u : 2u))
                    throw StorageFailure::Invalid;
                const JsValue key{context, field("key")};
                const JsValue value{context, set ? field("value") : JS_UNDEFINED};
                stage(key.get(), value.get(), set);
            }
        }
        else
            stage(args[0], method == StorageMethod::Set ? args[1] : JS_UNDEFINED, method == StorageMethod::Set);

        /* en: The complete bounded batch is now independent of JS. No plugin callback runs during framing.
         * zh_CN: 整批数据已完成限额检查并脱离 JS；传输帧期间不调用插件。 */
        const auto& io{call->io_};
        if (!write_message(io, ProviderEvent::StorageApply) ||
            !write_message(io, static_cast<std::uint32_t>(changes.size())))
            return JS_ThrowInternalError(context, "Storage unavailable");
        for (const auto& [key, json] : changes)
        {
            if (!write_message(io, static_cast<std::uint32_t>(key.size())) ||
                !write_message(io, json.empty() ? detail::kStorageMissing : static_cast<std::uint32_t>(json.size())) ||
                !io.write_(std::as_bytes(std::span{key})) ||
                (!json.empty() && !io.write_(std::as_bytes(std::span{json}))))
                return JS_ThrowInternalError(context, "Storage unavailable");
        }
        MediaReply reply{};
        if (!read_message(io, reply) || reply.ok_ > 1)
            return JS_ThrowInternalError(context, "Invalid storage reply");
        return call->storage_reply(context, reply, JS_NULL);
    }
    catch (StorageFailure failure)
    {
        if (failure == StorageFailure::JsException)
            return JS_EXCEPTION;
        return failure == StorageFailure::Limit ? JS_ThrowRangeError(context, "Storage request too large")
                                                : JS_ThrowTypeError(context, "Invalid storage request");
    }
    catch (const std::bad_alloc&)
    {
        return JS_ThrowOutOfMemory(context);
    }
    catch (...)
    {
        return JS_ThrowInternalError(context, "Storage unavailable");
    }

    static JSValue storage_get(JSContext* context, JSValueConst, int count, JSValueConst* args, int,
                               JSValueConst* data) noexcept
    {
        auto* call{static_cast<MediaCall*>(JS_GetContextOpaque(context))};
        if (!call || !JS_IsStrictEqual(context, data[0], call->ticket_) || count != 1 || !JS_IsString(args[0]))
            return JS_ThrowTypeError(context, "Invalid storage request");
        std::size_t length{};
        const auto* key{JS_ToCStringLen(context, &length, args[0])};
        if (!key)
            return JS_EXCEPTION;
        const bool allowed{length <= detail::kStorageKeyMax};
        const bool sent{allowed && write_message(call->io_, ProviderEvent::StorageGet) &&
                        write_message(call->io_, static_cast<std::uint32_t>(length)) &&
                        call->io_.write_(std::as_bytes(std::span{key, length}))};
        JS_FreeCString(context, key);
        if (!allowed)
            return JS_ThrowRangeError(context, "Storage key too long");
        std::uint32_t size{};
        if (!sent || !read_message(call->io_, size))
            return JS_ThrowInternalError(context, "Storage unavailable");
        JSValue payload{JS_NULL};
        if (size == detail::kStorageError)
        {
            MediaReply error{};
            if (!read_message(call->io_, error))
                return JS_ThrowInternalError(context, "Storage unavailable");
            if (error.ok_ != 0)
                return JS_ThrowInternalError(context, "Invalid storage reply");
            return call->storage_reply(context, error, JS_NULL);
        }
        if (size != detail::kStorageMissing)
        {
            if (size > detail::kStorageValueMax)
                return JS_ThrowInternalError(context, "Invalid storage reply");
            auto* buffer{static_cast<char*>(js_malloc(context, static_cast<std::size_t>(size) + 1))};
            if (!buffer)
                return JS_EXCEPTION;
            const bool received{call->io_.read_(std::as_writable_bytes(std::span{buffer, size}))};
            buffer[size] = '\0';
            payload      = received ? JS_ParseJSON(context, buffer, size, "storage")
                                    : JS_ThrowInternalError(context, "Storage unavailable");
            js_free(context, buffer);
            if (JS_IsException(payload))
                return JS_EXCEPTION;
        }
        const JsValue owned{context, payload};
        return call->storage_reply(context, MediaReply{.ok_ = 1}, owned.get());
    }

    JSValue storage_reply(JSContext* context, const MediaReply& reply, JSValue payload) const noexcept
    {
        /* en: Storage replies never alter the media result or its denial identity.
         * zh_CN: 存储回包不改变媒体结果或其拒绝对象身份。 */
        MediaCall     response{.io_ = io_, .ticket_ = JS_UNDEFINED, .importing_ = false, .reply_ = reply};
        const JsValue result{context, response.make_reply(context, payload)};
        JS_FreeValue(context, response.denied_);
        return JS_IsException(result.get()) ? JS_EXCEPTION : JS_NewSettledPromise(context, false, result.get());
    }

    static bool matches(JSContext* context, JSValue value, std::string_view expected) noexcept
    {
        if (!JS_IsString(value))
        {
            return false;
        }
        const JsValue text{context, JS_NewStringLen(context, expected.data(), expected.size())};
        return !JS_IsException(text.get()) && JS_IsStrictEqual(context, value, text.get());
    }

    JSValue make_reply(JSContext* context, JSValue storagePayload = JS_UNDEFINED) noexcept
    {
        const bool ok{reply_.ok_ == 1};
        JSValue    result{JS_NewObjectProto(context, JS_NULL)};
        if (JS_IsException(result))
        {
            return result;
        }
        const auto set{[context](JSValue obj, const char* name, JSValue value) {
            return !JS_IsException(value) &&
                   JS_DefinePropertyValueStr(context, obj, name, value, JS_PROP_ENUMERABLE) >= 0;
        }};
        JSValue    value{JS_UNDEFINED};
        if (ok && !JS_IsUndefined(storagePayload))
            value = JS_DupValue(context, storagePayload);
        else if (ok && !importing_)
        {
            value = JS_NewStringLen(context, reply_.value_.data(), reply_.value_.size());
        }
        else
        {
            value = JS_NewObjectProto(context, JS_NULL);
            if (!JS_IsException(value))
            {
                const auto str{[context, value, &set](const char* name, std::string_view text) {
                    return set(value, name, JS_NewStringLen(context, text.data(), text.size()));
                }};
                const auto safeDetails{[&]() {
                    const JsValue details{context, JS_NewObjectProto(context, JS_NULL)};
                    if (JS_IsException(details.get()) ||
                        (wire_text(reply_.messageKey_) == "plugin.storage_quota_exceeded" &&
                         !set(details.get(), "reason", JS_NewString(context, "StorageQuotaExceeded"))))
                        return false;
                    return set(value, "safeDetails", JS_DupValue(context, details.get()));
                }};
                const bool ready{
                    ok ? str("asset", {reply_.value_.data(), reply_.value_.size()}) &&
                             str("displayName", {reply_.title_.data(), reply_.titleSize_})
                       : str("code", wire_text(reply_.code_)) && str("messageKey", wire_text(reply_.messageKey_)) &&
                             set(value, "retryable", JS_NewBool(context, reply_.retryable_ != 0)) &&
                             set(value, "userActionRequired", JS_NewBool(context, reply_.userActionRequired_ != 0)) &&
                             safeDetails()};
                if (!ready)
                {
                    JS_FreeValue(context, value);
                    value = JS_EXCEPTION;
                }
            }
        }
        if (!set(result, ok ? "value" : "error", value) || !set(result, "ok", JS_NewBool(context, ok)))
        {
            JS_FreeValue(context, result);
            return JS_EXCEPTION;
        }
        if (!ok)
        {
            denied_ = JS_DupValue(context, result);
        }
        return result;
    }
};

[[nodiscard]] domain::Result<void> call_media(JSContext* context, JSValue provider, SessionCommand command,
                                              const MediaTicket& ticket, const SessionIo& io, std::uint8_t storageFlags,
                                              Startup& startup, const RejectionTracker& rejections, LogEvent& event)
{
    constexpr auto kFailure{"plugin.runtime_provider_call_failed"};
    const bool     importing{command == SessionCommand::ImportLocal};
    const bool     lyrics{command == SessionCommand::GetLyrics};
    const JsValue  method{context, JS_GetPropertyStr(context, provider,
                                                     importing ? "importLocal"
                                                     : lyrics  ? "getLyrics"
                                                               : "resolvePlayback")};
    if (auto status{check_step(method.get(), startup, kFailure)}; !status)
    {
        return status;
    }
    if (!JS_IsFunction(context, method.get()))
    {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_provider_capability_missing");
    }

    const CallLog log{context, startup,
                      importing ? LogEvent::Imported
                      : lyrics  ? LogEvent::None
                                : LogEvent::PlaybackResolved,
                      event};
    const JsValue handle{context, JS_NewStringLen(context, ticket.data(), ticket.size())};
    const JsValue request{context, JS_NewObjectProto(context, JS_NULL)};
    const JsValue argument{context, JS_NewObjectProto(context, JS_NULL)};
    const JsValue media{context, JS_NewObjectProto(context, JS_NULL)};
    const auto    name{importing ? "describe" : lyrics ? "getLyrics" : "createPlaybackRef"};
    auto          data{handle.get()};
    const JsValue callback{context, JS_IsException(data)
                                        ? JS_EXCEPTION
                                        : JS_NewCFunctionData(context, &MediaCall::invoke, 1, 0, 1, &data)};
    if ((storageFlags & detail::kStorageRead) && !JS_IsException(argument.get()) && !JS_IsException(data))
    {
        const JsValue storage{context, JS_NewObjectProto(context, JS_NULL)};
        const auto    bind{[&](const char* methodName, int arity, JSCFunctionData* function, StorageMethod kind) {
            const auto callbackValue{JS_NewCFunctionData(context, function, arity, static_cast<int>(kind), 1, &data)};
            return !JS_IsException(callbackValue) && JS_DefinePropertyValueStr(context, storage.get(), methodName,
                                                                               callbackValue, JS_PROP_ENUMERABLE) >= 0;
        }};
        if (JS_IsException(storage.get()) || !bind("get", 1, &MediaCall::storage_get, StorageMethod::Get) ||
            ((storageFlags & detail::kStorageWrite) &&
             (!bind("set", 2, &MediaCall::storage_apply, StorageMethod::Set) ||
              !bind("remove", 1, &MediaCall::storage_apply, StorageMethod::Remove) ||
              !bind("batch", 1, &MediaCall::storage_apply, StorageMethod::Batch))) ||
            JS_PreventExtensions(context, storage.get()) < 0 ||
            JS_DefinePropertyValueStr(context, argument.get(), "storage", JS_DupValue(context, storage.get()),
                                      JS_PROP_ENUMERABLE) < 0)
            return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_context_failed");
    }
    if (JS_IsException(callback.get()) || JS_IsException(request.get()) || JS_IsException(argument.get()) ||
        JS_IsException(media.get()) || !log.attach(context, argument.get()) ||
        JS_DefinePropertyValueStr(context, request.get(), "assetRef", JS_DupValue(context, data), JS_PROP_ENUMERABLE) <
            0 ||
        JS_DefinePropertyValueStr(context, media.get(), name, JS_DupValue(context, callback.get()),
                                  JS_PROP_ENUMERABLE) < 0 ||
        JS_DefinePropertyValueStr(context, argument.get(), "localMedia", JS_DupValue(context, media.get()),
                                  JS_PROP_ENUMERABLE) < 0 ||
        JS_PreventExtensions(context, request.get()) < 0 || JS_PreventExtensions(context, media.get()) < 0 ||
        JS_PreventExtensions(context, argument.get()) < 0)
    {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_context_failed");
    }
    MediaCall call{
        .io_ = io, .ticket_ = handle.get(), .importing_ = importing, .recordClass_ = JS_GetClassID(argument.get())};
    /* 旧调用保存的函数仍带旧别名，且仅在当前调用的同步栈和微任务队列中启用 Host 连接。 */
    JS_SetContextOpaque(context, &call);

    struct ClearCall
    {
        JSContext* context_;
        MediaCall& call_;

        ~ClearCall()
        {
            JS_SetContextOpaque(context_, nullptr);
            JS_FreeValue(context_, call_.denied_);
        }
    } clear{context, call};

    std::array    arguments{argument.get(), request.get()};
    const JsValue returned{context, JS_Call(context, method.get(), provider, arguments.size(), arguments.data())};
    if (auto status{check_step(returned.get(), startup, kFailure)}; !status)
    {
        return status;
    }
    const JsValue promise{context, JS_NewSettledPromise(context, false, returned.get())};
    if (auto status{settle(context, promise.get(), startup, rejections, kFailure)}; !status)
    {
        return status;
    }
    JS_SetContextOpaque(context, nullptr);
    const JsValue result{context, JS_PromiseResult(context, promise.get())};
    bool          valid{};
    if (call.called_ && !call.failed_ && JS_IsObject(result.get()))
    {
        if (call.reply_.ok_ == 0)
        {
            valid = JS_IsStrictEqual(context, result.get(), call.denied_);
        }
        else
        {
            const JsValue ok{context, JS_GetPropertyStr(context, result.get(), "ok")};
            const JsValue value{context, JS_GetPropertyStr(context, result.get(), "value")};
            if (JS_IsBool(ok.get()) && JS_ToBool(context, ok.get()) == 1 && lyrics)
            {
                valid =
                    MediaCall::matches(context, value.get(), {call.reply_.value_.data(), call.reply_.value_.size()});
            }
            else if (JS_IsBool(ok.get()) && JS_ToBool(context, ok.get()) == 1 && JS_IsObject(value.get()))
            {
                const JsValue id{context,
                                 JS_GetPropertyStr(context, value.get(), importing ? "stableId" : "playbackRef")};
                const JsValue field{context, JS_GetPropertyStr(context, value.get(), importing ? "title" : "kind")};
                valid =
                    MediaCall::matches(context, id.get(), {call.reply_.value_.data(), call.reply_.value_.size()}) &&
                    MediaCall::matches(context, field.get(),
                                       importing ? std::string_view{call.reply_.title_.data(), call.reply_.titleSize_}
                                                 : std::string_view{"local"});
            }
        }
    }
    if (auto status{startup.check()}; !status)
    {
        return status;
    }
    if (!valid)
    {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_provider_result_invalid");
    }
    auto status{settle_result(context, JS_UNDEFINED, startup, rejections, kFailure)};
    if (call.reply_.ok_ == 0)
    {
        event = LogEvent::None;
    }
    return status;
}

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
        if (!importing && !lyrics && command != SessionCommand::ResolvePlayback)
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
        const auto capability{importing ? plugin::ProviderCapability::ImportLocal
                              : lyrics  ? plugin::ProviderCapability::Lyrics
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
