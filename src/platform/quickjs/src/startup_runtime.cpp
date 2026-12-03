#include "toneferry/core/plugin/official_plugin_load.hpp"
#include "toneferry/platform/quickjs/detail/startup_worker.hpp"

#include <quickjs.h>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace toneferry::platform::quickjs {
namespace {

namespace domain = core::domain;
namespace plugin = core::plugin;

static_assert(QJS_VERSION_MAJOR == 0 && QJS_VERSION_MINOR == 18 && QJS_VERSION_PATCH == 0 &&
                  std::string_view{QJS_VERSION_SUFFIX}.empty(),
              "ToneFerry requires the QuickJS-NG 0.18.0 headers");

constexpr std::size_t kibibyte       = 1024;
constexpr std::size_t heapLimit      = 64 * kibibyte * kibibyte;
constexpr std::size_t stackLimit     = 512 * kibibyte;
constexpr std::size_t interruptLimit = 512;
constexpr std::size_t jobLimit       = 4096;
constexpr std::size_t rejectionLimit = 256;

// Account for the backing allocations QuickJS requests, including whole engine arenas.
// JS_SetMemoryLimit would reject before reaching these callbacks, losing the reason for the failure.
class HeapBudget {
public:
    [[nodiscard]] bool exceeded() const noexcept { return exceeded_; }

    static const JSMallocFunctions functions;

private:
    struct alignas(std::max_align_t) Block {
        std::size_t size;  // Payload size requested by QuickJS, not libc's padded usable size.
    };

    static Block* blockFor(void* ptr) noexcept { return static_cast<Block*>(ptr) - 1; }

    [[nodiscard]] bool fits(std::size_t size, std::size_t replaced = 0) noexcept {
        const auto remaining = heapLimit - (used_ - replaced);
        if (remaining < sizeof(Block) || size > remaining - sizeof(Block)) {
            exceeded_ = true;  // Sticky even if JS catches the exception. Allow small cleanup allocations.
            return false;
        }
        return true;
    }

    [[nodiscard]] void* allocate(std::size_t size, bool zeroFill) noexcept {
        if (!fits(size)) {
            return nullptr;
        }
        const auto total = sizeof(Block) + size;
        auto*      block = static_cast<Block*>(zeroFill ? std::calloc(1, total) : std::malloc(total));
        if (block == nullptr) {
            return nullptr;  // System allocation failure, not a quota rejection.
        }
        block->size  = size;
        used_       += total;
        return block + 1;
    }

    static void* calloc(void* opaque, std::size_t count, std::size_t size) noexcept {
        auto& budget = *static_cast<HeapBudget*>(opaque);
        if (size != 0 && count > heapLimit / size) {
            budget.exceeded_ = true;
            return nullptr;
        }
        return budget.allocate(count * size, true);
    }

    static void* malloc(void* opaque, std::size_t size) noexcept {
        return static_cast<HeapBudget*>(opaque)->allocate(size, false);
    }

    static void free(void* opaque, void* ptr) noexcept {
        if (ptr == nullptr) {
            return;
        }
        auto& budget  = *static_cast<HeapBudget*>(opaque);
        auto* block   = blockFor(ptr);
        budget.used_ -= sizeof(Block) + block->size;
        std::free(block);
    }

    static void* realloc(void* opaque, void* ptr, std::size_t size) noexcept {
        if (ptr == nullptr) {
            return malloc(opaque, size);
        }
        if (size == 0) {
            free(opaque, ptr);
            return nullptr;
        }
        auto&      budget   = *static_cast<HeapBudget*>(opaque);
        auto*      block    = blockFor(ptr);
        const auto replaced = sizeof(Block) + block->size;
        if (!budget.fits(size, replaced)) {
            return nullptr;
        }
        const auto total = sizeof(Block) + size;
        auto*      next  = static_cast<Block*>(std::realloc(block, total));
        if (next == nullptr) {
            return nullptr;  // The original allocation and its charge are still live.
        }
        next->size   = size;
        budget.used_ = budget.used_ - replaced + total;
        return next + 1;
    }

    static std::size_t usableSize(const void* ptr) noexcept {
        return ptr == nullptr ? 0 : (static_cast<const Block*>(ptr) - 1)->size;
    }

    std::size_t used_     = 0;
    bool        exceeded_ = false;
};

const JSMallocFunctions HeapBudget::functions{&calloc, &malloc, &free, &realloc, &usableSize};

class JsValue {
public:
    JsValue(JSContext* context, JSValue value) : context_(context), value_(value) {}
    JsValue(const JsValue&)            = delete;
    JsValue& operator=(const JsValue&) = delete;
    ~JsValue() { JS_FreeValue(context_, value_); }
    [[nodiscard]] JSValue get() const noexcept { return value_; }

private:
    JSContext* context_;
    JSValue    value_;
};

// Keep rejected promises alive until handled so an engine object address cannot be reused.
class RejectionTracker {
public:
    explicit RejectionTracker(JSContext* context) : context_(context) {
        JS_SetHostPromiseRejectionTracker(JS_GetRuntime(context_), &RejectionTracker::changed, this);
    }
    RejectionTracker(const RejectionTracker&)            = delete;
    RejectionTracker& operator=(const RejectionTracker&) = delete;
    ~RejectionTracker() {
        JS_SetHostPromiseRejectionTracker(JS_GetRuntime(context_), nullptr, nullptr);
        for (std::size_t i = 0; i < count_; ++i) {
            JS_FreeValue(context_, pending_[i]);
        }
    }

    [[nodiscard]] bool overflowed() const noexcept { return overflowed_; }
    [[nodiscard]] bool hasUnhandled() const noexcept { return count_ != 0; }

private:
    static void changed(JSContext* context, JSValueConst promise, JSValueConst /*reason*/, bool handled,
                        void* opaque) noexcept {
        auto& self = *static_cast<RejectionTracker*>(opaque);
        for (std::size_t i = 0; i < self.count_; ++i) {
            if (JS_VALUE_GET_PTR(self.pending_[i]) == JS_VALUE_GET_PTR(promise)) {
                if (handled) {
                    const auto removed = self.pending_[i];
                    self.pending_[i]   = self.pending_[--self.count_];
                    JS_FreeValue(context, removed);
                }
                return;
            }
        }
        if (handled) {
            return;
        }
        if (self.count_ == self.pending_.size()) {
            self.overflowed_ = true;
            return;
        }
        self.pending_[self.count_++] = JS_DupValue(context, promise);
    }

    JSContext*                          context_;
    std::array<JSValue, rejectionLimit> pending_{};
    std::size_t                         count_      = 0;
    bool                                overflowed_ = false;
};

struct Startup {
    const plugin::OfficialLocalPluginLoadPlan& plan;
    HeapBudget                                 heap{};
    std::size_t                                pollsRemaining = interruptLimit;
    std::size_t                                jobsRemaining  = jobLimit;
    bool                                       deniedImport   = false;

    [[nodiscard]] std::unexpected<domain::ServiceError> fail(domain::ErrorCode code, const char* key) const {
        return std::unexpected(domain::ServiceError{
            .code        = code,
            .messageKey  = key,
            .safeDetails = {},
        });
    }

    [[nodiscard]] domain::Result<void> check() const {
        if (heap.exceeded()) {
            return fail(domain::ErrorCode::PluginFailure, "plugin.runtime_heap_budget_exceeded");
        }
        if (pollsRemaining == 0) {
            return fail(domain::ErrorCode::PluginFailure, "plugin.runtime_interrupt_budget_exceeded");
        }
        if (deniedImport) {
            return fail(domain::ErrorCode::Forbidden, "plugin.runtime_import_denied");
        }
        return {};
    }
};

int interrupt(JSContext* /*context*/, void* opaque) noexcept {
    auto& startup = *static_cast<Startup*>(opaque);
    if (startup.pollsRemaining > 0) {
        --startup.pollsRemaining;
    }
    return (startup.heap.exceeded() || startup.pollsRemaining == 0) ? 1 : 0;
}

void denyImport(JSContext* context, Startup& startup) noexcept {
    startup.deniedImport = true;
    JS_ThrowReferenceError(context, "Import is not permitted");
}

// QuickJS-NG 0.18.0 passes module specifiers as C strings, without their lengths.
// Conservatively reject raw NUL and NUL-producing escape spellings anywhere in module source,
// rather than trying to identify import strings with a second JavaScript parser.
[[nodiscard]] bool mayProduceNul(std::string_view source) noexcept {
    if (source.find('\0') != std::string_view::npos) {
        return true;
    }
    for (auto slash = source.find('\\'); slash != std::string_view::npos; slash = source.find('\\')) {
        source.remove_prefix(slash + 1);
        if (source.starts_with('0') || source.starts_with("x00") || source.starts_with("u0000")) {
            return true;
        }
        if (source.starts_with("u{")) {
            constexpr std::size_t digitsStart = std::string_view{"u{"}.size();
            const auto            end         = source.find_first_not_of('0', digitsStart);
            if (end != std::string_view::npos && end > digitsStart && source[end] == '}') {
                return true;
            }
        }
        if (source.starts_with('\\')) {
            source.remove_prefix(1);  // Escaped backslash, not another escape introducer.
        }
    }
    return false;
}

[[nodiscard]] JSValue compileModule(JSContext* context, const std::string& source, const char* path,
                                    Startup& startup) noexcept {
    if (mayProduceNul(source)) {
        denyImport(context, startup);
        return JS_EXCEPTION;
    }
    return JS_Eval(context, source.c_str(), source.size(), path, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
}

char* normalizeModule(JSContext* context, const char* importer, const char* specifier, void* opaque) noexcept {
    auto&                  startup = *static_cast<Startup*>(opaque);
    const std::string_view from{importer};
    const std::string_view request{specifier};
    if (!request.starts_with("./") || (!request.ends_with(".js") && !request.ends_with(".mjs"))) {
        denyImport(context, startup);
        return nullptr;
    }
    const auto slash = from.rfind('/');
    const auto base  = slash == std::string_view::npos ? std::string_view{} : from.substr(0, slash + 1);
    const auto name  = request.substr(2);  // No normalization of dot segments or percent escapes.
    const auto size  = base.size() + name.size();
    auto*      path  = static_cast<char*>(js_malloc(context, size + 1));
    if (path == nullptr) {
        return nullptr;
    }
    if (!base.empty()) {
        std::memcpy(path, base.data(), base.size());
    }
    std::memcpy(path + base.size(), name.data(), name.size());
    path[size] = '\0';
    // Only paths recorded in the validated bundle can resolve; there is no filesystem fallback.
    if (!startup.plan.file(std::string_view{path, size})) {
        js_free(context, path);
        denyImport(context, startup);
        return nullptr;
    }
    return path;
}

JSModuleDef* loadModule(JSContext* context, const char* path, void* opaque, JSValueConst /*attributes*/) noexcept {
    auto&      startup = *static_cast<Startup*>(opaque);
    const auto bytes   = startup.plan.file(path);
    if (!bytes) {
        denyImport(context, startup);
        return nullptr;
    }
    const JsValue module{context, compileModule(context, *bytes, path, startup)};
    if (JS_IsException(module.get())) {
        return nullptr;
    }
    // The context keeps the module definition in its loaded-module list.
    return static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(module.get()));
}

// QuickJS treats a static `with {}` as no attributes and does not call this checker for it.
int denyImportAttributes(JSContext* context, void* opaque, JSValueConst /*attributes*/) noexcept {
    denyImport(context, *static_cast<Startup*>(opaque));
    return -1;
}

void denyDynamicImport(JSContext* context, const char* /*importer*/, const char* /*specifier*/, JSValue token,
                       JSValueConst /*attributes*/, void* opaque) noexcept {
    denyImport(context, *static_cast<Startup*>(opaque));
    // QuickJS transfers the token to the callback; this call consumes it and the exception.
    static_cast<void>(JS_FinishDynamicImport(context, token, JS_EXCEPTION, JS_GetException(context)));
}

[[nodiscard]] domain::Result<void> checkStep(JSValue value, const Startup& startup, const char* failure) {
    if (auto status = startup.check(); !status) {
        return status;
    }
    if (JS_IsException(value)) {
        return startup.fail(domain::ErrorCode::PluginFailure, failure);
    }
    return {};
}

[[nodiscard]] domain::Result<void> settle(JSContext* context, JSValue value, Startup& startup,
                                          const RejectionTracker& rejections, const char* failure) {
    auto* runtime = JS_GetRuntime(context);
    for (;;) {
        if (auto status = checkStep(value, startup, failure); !status) {
            return status;
        }
        if (rejections.overflowed()) {
            return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_rejection_budget_exceeded");
        }
        const auto state = JS_PromiseState(context, value);
        if (state == JS_PROMISE_REJECTED) {
            // Do not stringify JavaScript exceptions (it can execute plugin code or disclose data).
            return startup.fail(domain::ErrorCode::PluginFailure, failure);
        }
        if (state == JS_PROMISE_NOT_A_PROMISE) {
            return startup.fail(domain::ErrorCode::PluginFailure, failure);
        }
        // Even a fulfilled promise can leave a dynamic-import job waiting for the policy callback.
        if (!JS_IsJobPending(runtime)) {
            if (state == JS_PROMISE_PENDING) {
                return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_promise_unsettled");
            }
            return {};
        }
        if (startup.jobsRemaining == 0) {
            return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_job_budget_exceeded");
        }
        --startup.jobsRemaining;
        JSContext* jobContext = nullptr;
        if (JS_ExecutePendingJob(runtime, &jobContext) < 0) {
            if (auto status = startup.check(); !status) {
                return status;
            }
            return startup.fail(domain::ErrorCode::PluginFailure, failure);
        }
    }
}

[[nodiscard]] domain::Result<void> runStartup(Startup& startup, JSContext* context) {
    RejectionTracker rejections{context};
    const auto       bytes     = startup.plan.entryBytes();
    const auto       entryPath = startup.plan.manifest().entry;
    if (auto status = startup.check(); !status) {
        return status;
    }
    const JsValue module{context, compileModule(context, *bytes, entryPath.c_str(), startup)};
    if (auto status = checkStep(module.get(), startup, "plugin.runtime_compile_failed"); !status) {
        return status;
    }

    const JsValue evaluation{context, JS_EvalFunction(context, JS_DupValue(context, module.get()))};
    if (auto status = settle(context, evaluation.get(), startup, rejections, "plugin.runtime_evaluation_failed");
        !status) {
        return status;
    }

    auto*         definition = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(module.get()));
    const JsValue exports{context, JS_GetModuleNamespace(context, definition)};
    if (auto status = checkStep(exports.get(), startup, "plugin.runtime_exports_unavailable"); !status) {
        return status;
    }
    const JsValue provider{context, JS_GetPropertyStr(context, exports.get(), "default")};
    if (auto status = startup.check(); !status) {
        return status;
    }
    if (!JS_IsObject(provider.get())) {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_provider_missing");
    }
    const JsValue initialize{context, JS_GetPropertyStr(context, provider.get(), "initialize")};
    if (auto status = checkStep(initialize.get(), startup, "plugin.runtime_initialize_failed"); !status) {
        return status;
    }
    if (!JS_IsFunction(context, initialize.get())) {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_initialize_missing");
    }
    const JsValue startupContext{context, JS_NewObjectProto(context, JS_NULL)};
    const bool    contextReady =
        !JS_IsException(startupContext.get()) && JS_PreventExtensions(context, startupContext.get()) >= 0;
    if (auto status = startup.check(); !status) {
        return status;
    }
    if (!contextReady) {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_context_failed");
    }
    JSValue        argument = startupContext.get();
    const JsValue  result{context, JS_Call(context, initialize.get(), provider.get(), 1, &argument)};
    constexpr auto failure = "plugin.runtime_initialize_failed";
    if (auto status = checkStep(result.get(), startup, failure); !status) {
        return status;
    }
    // Use the intrinsic Promise resolver so synchronous results and thenables follow await semantics.
    const JsValue promise{context, JS_NewSettledPromise(context, false, result.get())};
    if (auto status = settle(context, promise.get(), startup, rejections, failure); !status) {
        return status;
    }
    if (rejections.hasUnhandled()) {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_unhandled_rejection");
    }
    return {};
}

[[nodiscard]] domain::Result<void> runWithRuntime(Startup& startup) {
    const std::unique_ptr<JSRuntime, decltype(&JS_FreeRuntime)> runtime{
        JS_NewRuntime2(&HeapBudget::functions, &startup.heap), &JS_FreeRuntime};
    if (auto status = startup.check(); !status) {
        return status;
    }
    if (!runtime) {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_create_failed");
    }
    JS_SetMaxStackSize(runtime.get(), stackLimit);
    JS_SetCanBlock(runtime.get(), false);
    JS_SetInterruptHandler(runtime.get(), &interrupt, &startup);
    JS_SetModuleLoaderFunc2(runtime.get(), &normalizeModule, &loadModule, &denyImportAttributes, &startup);
    JS_SetDynamicImportFunc(runtime.get(), &denyDynamicImport, &startup);

    const std::unique_ptr<JSContext, decltype(&JS_FreeContext)> context{JS_NewContext(runtime.get()), &JS_FreeContext};
    if (auto status = startup.check(); !status) {
        return status;
    }
    if (!context) {
        return startup.fail(domain::ErrorCode::PluginFailure, "plugin.runtime_context_failed");
    }
    return runStartup(startup, context.get());
}

}  // namespace

domain::Result<void> detail::runOfficialPluginStartup(std::span<const std::byte>      archive,
                                                      const plugin::Ed25519PublicKey& officialKey) {
    auto verified = plugin::verifyOfficialLocalPlugin(archive, officialKey);
    if (!verified) {
        return std::unexpected(std::move(verified.error()));
    }
    auto plan = plugin::prepareOfficialLocalPlugin(std::move(*verified), JS_GetVersion());
    if (!plan) {
        return std::unexpected(std::move(plan.error()));
    }

    Startup startup{.plan = *plan};
    auto    result = runWithRuntime(startup);
    if (!result) {
        return result;  // Preserve the failure that already stopped startup.
    }
    // Releasing JS values or the engine can allocate. Do not report success until teardown completes.
    return startup.check();
}

}  // namespace toneferry::platform::quickjs
