#include <quickjs.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>
#include <unistd.h>

namespace
{

void request_over_budget_during_teardown(JSRuntime* runtime, void* /*opaque*/) noexcept
{
    // Fault injection runs inside JS_FreeRuntime, after the JS initializer has returned.
    js_free_rt(runtime, js_malloc_rt(runtime, 80U * 1024 * 1024));
}

bool configure_teardown_fault(JSRuntime* runtime) noexcept
{
    try
    {
        const auto* directory = std::getenv("TONE_FERRY_STARTUP_TEST_DIRECTORY");
        return directory == nullptr ||
               !std::filesystem::exists(std::filesystem::path{directory} / "reject-on-teardown") ||
               JS_AddRuntimeFinalizer(runtime, &request_over_budget_during_teardown, nullptr) == 0;
    }
    catch (...)
    {
        return false;
    }
}

JSValue block_in_native(JSContext* context, JSValueConst /*receiver*/, int /*argc*/, JSValueConst* /*argv*/) noexcept
{
    try
    {
        const auto* directory = std::getenv("TONE_FERRY_STARTUP_TEST_DIRECTORY");
        if (directory == nullptr)
        {
            return JS_ThrowInternalError(context, "Missing test fixture directory");
        }
        const std::filesystem::path root{directory};
        // Publish entry from inside the native function invoked by the signed JS initialize().
        std::ofstream marker(root / "entered.tmp");
        marker << ::getpid() << '\n';
        marker.close();
        if (!marker)
        {
            return JS_ThrowInternalError(context, "Could not publish test fixture entry");
        }
        std::filesystem::rename(root / "entered.tmp", root / "entered");
        using namespace std::chrono_literals;
        // Bound the fixture itself so a regression does not hang the test runner.
        const auto limit = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < limit)
        {
            if (std::filesystem::exists(root / "release"))
            {
                return JS_UNDEFINED;
            }
            std::this_thread::sleep_for(2ms);
        }
    }
    catch (...)
    {
        return JS_ThrowInternalError(context, "Could not synchronize with test fixture");
    }
    return JS_ThrowInternalError(context, "Test fixture was not released");
}

}  // namespace

// Only the fixture binary wraps this symbol. The shipped worker has no test globals or hooks.
extern "C" JSContext* __real_JS_NewContext(JSRuntime* runtime);

extern "C" JSContext* __wrap_JS_NewContext(JSRuntime* runtime)
{
    auto* context = __real_JS_NewContext(runtime);
    if (context == nullptr)
    {
        return nullptr;
    }
    if (!configure_teardown_fault(runtime))
    {
        JS_FreeContext(context);
        return nullptr;
    }
    const auto callback = JS_NewCFunction(context, &block_in_native, "blockInNative", 0);
    if (JS_IsException(callback))
    {
        JS_FreeContext(context);
        return nullptr;
    }
    const auto global = JS_GetGlobalObject(context);
    const auto added  = JS_SetPropertyStr(context, global, "blockInNative", callback);
    JS_FreeValue(context, global);
    if (added < 0)
    {
        JS_FreeContext(context);
        return nullptr;
    }
    return context;
}
