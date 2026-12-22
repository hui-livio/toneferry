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
namespace runtime_detail
{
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
    const bool     searching{command == SessionCommand::Search};
    const bool     receipt{searching || command == SessionCommand::GetLyrics};
    const JsValue  method{context, JS_GetPropertyStr(context, provider,
                                                     importing   ? "importLocal"
                                                     : searching ? "search"
                                                     : receipt   ? "getLyrics"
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
                      : receipt ? LogEvent::None
                                : LogEvent::PlaybackResolved,
                      event};
    const JsValue handle{context, JS_NewStringLen(context, ticket.data(), ticket.size())};
    const JsValue request{context, JS_NewObjectProto(context, JS_NULL)};
    const JsValue argument{context, JS_NewObjectProto(context, JS_NULL)};
    const JsValue media{context, JS_NewObjectProto(context, JS_NULL)};
    const auto    name{importing ? "describe" : searching ? "query" : receipt ? "getLyrics" : "createPlaybackRef"};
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
        JS_DefinePropertyValueStr(context, request.get(), searching ? "queryRef" : "assetRef",
                                  JS_DupValue(context, data), JS_PROP_ENUMERABLE) < 0 ||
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
            if (JS_IsBool(ok.get()) && JS_ToBool(context, ok.get()) == 1 && receipt)
            {
                valid =
                    MediaCall::matches(context, value.get(), {call.reply_.value_.data(), call.reply_.value_.size()});
            }
            else if (!receipt && JS_IsBool(ok.get()) && JS_ToBool(context, ok.get()) == 1 && JS_IsObject(value.get()))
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

} /* namespace runtime_detail */

} /* namespace tone_ferry::platform::quickjs */
