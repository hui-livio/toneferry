#include <quickjs.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>

namespace
{

// JS 值必须先于所属 Context 释放。
// JavaScript values must be released before their owning context.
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

    [[nodiscard]] JSValue get() const
    {
        return value_;
    }

private:
    JSContext* context_;
    JSValue    value_;
};

int fail(const char* message)
{
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

}  // namespace

int main()
{
    const std::unique_ptr<JSRuntime, decltype(&JS_FreeRuntime)> runtime{JS_NewRuntime(), JS_FreeRuntime};
    if (!runtime)
    {
        return fail("Cannot create QuickJS-NG runtime");
    }
    const std::unique_ptr<JSContext, decltype(&JS_FreeContext)> context{JS_NewContext(runtime.get()), JS_FreeContext};
    if (!context)
    {
        return fail("Cannot create QuickJS-NG context");
    }

    // 只加载内置 ESM 脚本，不注册文件、网络或模块加载 API。
    // Evaluate only the built-in ESM fixture, without filesystem, network or module loader APIs.
    constexpr std::string_view kSource = "export default { async initialize() { return true; } };";
    auto*                      ctx     = context.get();
    const JsValue              module{ctx, JS_Eval(ctx, kSource.data(), kSource.size(), "provider-spike.mjs",
                                                   JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY)};
    if (JS_IsException(module.get()))
    {
        return fail("QuickJS-NG could not compile the ESM fixture");
    }

    // JS_EvalFunction 会消费参数，因此用副本执行并保留模块引用供读取导出。
    // Evaluation consumes its argument; pass a duplicate and retain the module for export lookup.
    const JsValue evaluation{ctx, JS_EvalFunction(ctx, JS_DupValue(ctx, module.get()))};
    if (JS_IsException(evaluation.get()) || JS_PromiseState(ctx, evaluation.get()) != JS_PROMISE_FULFILLED)
    {
        return fail("QuickJS-NG did not evaluate the ESM fixture successfully");
    }
    auto*         definition = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(module.get()));
    const JsValue exports{ctx, JS_GetModuleNamespace(ctx, definition)};
    if (!JS_IsObject(exports.get()))
    {
        return fail("QuickJS-NG did not return a module namespace");
    }
    const JsValue provider{ctx, JS_GetPropertyStr(ctx, exports.get(), "default")};
    if (!JS_IsObject(provider.get()))
    {
        return fail("ESM fixture did not provide a default export object");
    }
    const JsValue initialize{ctx, JS_GetPropertyStr(ctx, provider.get(), "initialize")};
    if (!JS_IsFunction(ctx, initialize.get()))
    {
        return fail("Default export did not expose initialize()");
    }
    const JsValue promise{ctx, JS_Call(ctx, initialize.get(), provider.get(), 0, nullptr)};
    if (JS_IsException(promise.get()) || JS_PromiseState(ctx, promise.get()) != JS_PROMISE_FULFILLED)
    {
        return fail("Provider initialize() did not return a fulfilled promise");
    }
    const JsValue result{ctx, JS_PromiseResult(ctx, promise.get())};
    if (!JS_IsBool(result.get()) || JS_ToBool(ctx, result.get()) != 1)
    {
        return fail("Provider initialize() returned an unexpected value");
    }

    std::cout << "QuickJS-NG loaded an ESM default export and called its async initialize()\n";
    return EXIT_SUCCESS;
}
