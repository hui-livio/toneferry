module ToneFerry.Platform.QuickJS:SessionStorage;

import std;
import :StorageTypes;
import :HostReply;
import :WorkerChannel;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.QuickJS.Protocol;

namespace tone_ferry::platform::quickjs::detail
{
namespace domain = core::domain;
namespace plugin = core::plugin;

/** en: A session owns the verified scope and reader together. Only the writer is optional.
 * zh_CN: 会话同时持有已验证的授权范围与读取回调，只有写入回调可缺省。 */
struct SessionStorage
{
    StorageScope  scope_;
    StorageHost   reader_;
    StorageWriter writer_;
};

[[nodiscard]] domain::Result<std::optional<SessionStorage>>
bind_storage(std::span<const std::byte> archive, const std::optional<plugin::Ed25519PublicKey>& officialKey,
             const WorkerWait& wait, StorageHost&& reader, StorageWriter&& writer)
{
    if (!reader)
        return std::nullopt;
    /* en: Derive authority from the pinned archive, never from the worker or its reported version.
       zh_CN: 只从固定公钥验证过的包提取授权，不使用 Worker 提供的版本或身份。 */
    if (auto active{wait.check()}; !active)
        return std::unexpected{std::move(active.error())};
    auto verified{plugin::verify_official_local_plugin(archive, officialKey)};
    if (!verified)
        return std::unexpected{std::move(verified.error())};
    auto plan{plugin::prepare_official_local_plugin(std::move(*verified), plugin::kOfficialLocalQuickJsVersion)};
    if (!plan)
        return std::unexpected{std::move(plan.error())};
    if (auto permission{plan->host_grants().storage_}; permission && permission->maxKeys_ && permission->quotaBytes_)
    {
        auto manifest{plan->manifest()};
        return SessionStorage{
            .scope_ = {domain::PluginId{std::move(manifest.id_)}, std::move(manifest.version_), permission->quotaBytes_,
                       permission->maxKeys_},
            .reader_ = std::move(reader),
            .writer_ = std::move(writer)
        };
    }
    return std::nullopt;
}

/* en: A framing failure closes the session. Never allocate from an unbounded length or expose a batch prefix.
 * zh_CN: 帧错误会关闭会话；不按未校验长度分配内存，也不向宿主交付部分批次。 */
std::optional<std::vector<StorageWrite>> receive_storage_batch(const WorkerChannel& io)
{
    std::uint32_t count{};
    if (!io.receive(count) || count > kStorageBatchMax)
        return std::nullopt;
    std::vector<StorageWrite> batch;
    batch.reserve(count);
    auto remaining{kStorageBatchBytes};
    for (std::uint32_t i{}; i < count; ++i)
    {
        std::uint32_t keyLen{}, byteLen{};
        if (!io.receive(keyLen) || !io.receive(byteLen) || keyLen > kStorageKeyMax || keyLen > remaining)
            return std::nullopt;
        remaining -= keyLen;
        const bool set{byteLen != kStorageMissing};
        if (set && (byteLen > kStorageValueMax || byteLen > remaining))
            return std::nullopt;
        auto& change{batch.emplace_back()};
        change.key_.resize(keyLen);
        if (!io.receive_bytes(std::as_writable_bytes(std::span{change.key_})))
            return std::nullopt;
        if (set)
        {
            remaining -= byteLen;
            if (!io.receive_bytes(std::span{change.value_.emplace(byteLen)}))
                return std::nullopt;
        }
    }
    return batch;
}

domain::Result<void> validate_storage_batch(const std::vector<StorageWrite>& batch, const StorageScope& scope,
                                            const WorkerWait& wait)
{
    /* en: Only final sets contribute to the minimum possible occupancy. The writer must check existing rows atomically.
     * zh_CN: 仅最终保留的键计入最低占用量；写入回调必须在事务内核对已有记录。 */
    std::map<std::string_view, std::size_t> sizes;
    for (const auto& [key, value] : batch)
    {
        if (auto active{wait.check()}; !active)
            return active;
        if (!value)
            sizes.erase(key);
        else
        {
            if (value->empty() ||
                !plugin::storage_json_allowed({reinterpret_cast<const char*>(value->data()), value->size()}))
                return wait.fail(domain::ErrorCode::Forbidden, "plugin.storage_payload_forbidden");
            sizes[key] = value->size();
        }
    }
    std::size_t bytes{};
    for (const auto size : sizes | std::views::values)
        bytes += size;
    if (sizes.size() > scope.maxKeys_ || bytes > scope.quotaBytes_)
        return wait.fail(domain::ErrorCode::StorageFailure, "plugin.storage_quota_exceeded");
    return {};
}

/** en: Borrow the session and channel on Plugin for exactly one command. Never carry write state into the next call.
 * zh_CN: 在 Plugin 域仅为一条命令借用会话和通道，写入状态不可跨调用保留。 */
class StorageCall
{
public:
    StorageCall(const std::optional<SessionStorage>& storage, SessionCommand command, const WorkerChannel& io,
                const WorkerWait& wait) noexcept
        : storage_{storage}, io_{io}, wait_{wait},
          allowed_{command == SessionCommand::ImportLocal || command == SessionCommand::ResolvePlayback}
    {
    }

    [[nodiscard]] std::uint8_t grant() const noexcept
    {
        if (!allowed_ || !storage_)
            return 0;
        return storage_->writer_ ? kStorageRead | kStorageWrite : kStorageRead;
    }

    [[nodiscard]] bool dispatch(ProviderEvent event)
    {
        /* en: Deny storage on page requests even if a worker ignores the advertised grant.
           zh_CN: 即使 Worker 忽略下发的授权位，页面请求也不能访问存储。 */
        if (!allowed_)
            return false;
        if (event == ProviderEvent::StorageApply)
            return apply();
        return event == ProviderEvent::StorageGet && storage_ && get(*storage_);
    }

    [[nodiscard]] bool commit_unconfirmed() const noexcept
    {
        return commitUnconfirmed_;
    }

private:
    [[nodiscard]] bool apply()
    {
        auto batch{receive_storage_batch(io_)};
        if (!batch || !wait_.active())
            return false;
        domain::Result<void> result{
            storage_ && storage_->writer_
                ? validate_storage_batch(*batch, storage_->scope_, wait_)
                : domain::Result<void>{wait_.fail(domain::ErrorCode::Forbidden, "plugin.storage_permission_missing")}};
        if (result)
        {
            auto operation{wait_.operation_};
            operation.deadline_ = wait_.deadline_;
            if (!wait_.active())
                return false;
            try
            {
                result = storage_->writer_(storage_->scope_, std::move(*batch), operation);
            }
            catch (...)
            {
                result = wait_.fail(domain::ErrorCode::OutcomeUnknown, "plugin.storage_commit_unconfirmed");
            }
        }
        const bool outcomeUnknown{!result && result.error().code_ == domain::ErrorCode::OutcomeUnknown};
        if (outcomeUnknown)
            result.error().retryable_ = false;
        /* en: A socket send does not acknowledge the write. Keep possible commits until the call completes.
         * zh_CN: 写入套接字不代表写回执已确认；可能已提交的写入须跟踪到调用完成。 */
        commitUnconfirmed_ |= result.has_value() || outcomeUnknown;

        return io_.send(result ? MediaReply{.ok_ = 1} : media_error(result.error()));
    }

    [[nodiscard]] bool get(const SessionStorage& storage) const
    {
        std::uint32_t size{};
        if (!io_.receive(size) || size > kStorageKeyMax)
            return false;
        std::string key(size, '\0');
        if (!io_.receive_bytes(std::as_writable_bytes(std::span{key})) || !wait_.active())
            return false;
        auto operation{wait_.operation_};
        operation.deadline_ = wait_.deadline_;
        auto value{storage.reader_(storage.scope_, key, operation)};
        if (value && *value && ((*value)->size() > kStorageValueMax || (*value)->size() > storage.scope_.quotaBytes_))
            value = wait_.fail(domain::ErrorCode::StorageFailure, "plugin.storage_value_size");

        if (!value)
            return io_.send(kStorageError) && io_.send(media_error(value.error()));
        if (!*value)
            return io_.send(kStorageMissing);
        return io_.send(static_cast<std::uint32_t>((*value)->size())) && io_.send_bytes(**value);
    }

    const std::optional<SessionStorage>& storage_;
    const WorkerChannel&                 io_;
    const WorkerWait&                    wait_;
    const bool                           allowed_;
    bool                                 commitUnconfirmed_{};
};

} /* namespace tone_ferry::platform::quickjs::detail */
