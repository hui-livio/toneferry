module;

#include <cerrno>
#include <fcntl.h>
#include <linux/fs.h>
#include <optional>
#include <sqlite3.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

module ToneFerry.Core.Data;

import std;
import ToneFerry.Core.Domain;
import :Connection;
import :Repository;
import :PluginStorageRows;
import :LocalAssetRows;
import :LocalQueueRows;

namespace tone_ferry::core::data
{
using namespace database_detail;

namespace
{
Result<std::optional<PluginActivation>> activation_of(sqlite3* db, const domain::PluginId& id)
{
    auto row{read_plugin_activation(db, id.value())};
    if (!row)
        return sqlite_failure(row.error(), "plugin.activation_read");
    if (!*row)
        return std::nullopt;
    const auto& [state, key]{**row};
    if (state != "enabled" && state != "disabled")
        return failure(ErrorCode::IntegrityFailure, "plugin.activation_invalid");
    return PluginActivation{key, state == "enabled"};
}

Result<void> write_activation(sqlite3* db, const domain::PluginId& id, const PluginActivation& activation)
{
    /* en: An activation record alone grants no storage access. Leave both slots unset on first
         * use and never replace an installation's key, manifest or version during a toggle.
         * zh_CN: 启停记录本身不授予存储访问权。首次写入保留空版本槽，切换时不替换原有公钥、清单或版本。 */
    auto statement{
        prepare(db,
                "INSERT INTO plugins(plugin_id,pinned_signer_public_key,state,manifest_json,installed_at,updated_at) "
                "VALUES(?1,?2,?3,'{}',?4,?4) ON CONFLICT(plugin_id) DO UPDATE SET "
                "state=excluded.state,updated_at=excluded.updated_at",
                "plugin.activation_write")};
    if (!statement)
        return std::unexpected{std::move(statement.error())};
    auto*      row{statement->get()};
    const auto now{
        std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
    const auto& key{activation.pinnedKey_};
    for (const auto code :
         {sqlite3_bind_text64(row, 1, id.value().data(), id.value().size(), SQLITE_TRANSIENT, SQLITE_UTF8),
          sqlite3_bind_blob64(row, 2, key.data(), key.size(), SQLITE_TRANSIENT),
          sqlite3_bind_text(row, 3, activation.enabled_ ? "enabled" : "disabled", -1, SQLITE_STATIC),
          sqlite3_bind_int64(row, 4, now)})
        if (code != SQLITE_OK)
            return sqlite_failure(code, "plugin.activation_bind");
    if (const auto code{sqlite3_step(row)}; code != SQLITE_DONE)
        return sqlite_failure(code, "plugin.activation_write");
    const auto saved{activation_of(db, id)};
    if (!saved)
        return std::unexpected{saved.error()};
    if (*saved != activation)
        return failure(ErrorCode::StorageFailure, "plugin.activation_unconfirmed");
    return {};
}
} /* namespace */

Result<std::optional<PluginActivation>> DatabaseService::load_plugin_activation(const domain::PluginId& id) const
{
    if (id.value().empty() || id.value().contains('\0'))
        return failure(ErrorCode::InvalidArgument, "plugin.activation_id");
    return transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) { return activation_of(db, id); });
}

Result<void> DatabaseService::set_plugin_activation(const domain::PluginId& id, const PluginActivation& activation)
{
    if (id.value().empty() || id.value().contains('\0'))
        return failure(ErrorCode::InvalidArgument, "plugin.activation_id");
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<void> {
        const auto prior{activation_of(db, id)};
        if (!prior)
            return std::unexpected{prior.error()};
        if (*prior && (**prior).pinnedKey_ != activation.pinnedKey_)
            return failure(ErrorCode::Forbidden, "plugin.activation_signer_changed");
        if (*prior == activation)
            return {};
        return write_activation(db, id, activation);
    });
}

namespace
{
bool valid_package(const PluginVersion& package)
{
    const auto  text = [](const std::string& value) { return !value.empty() && !value.contains('\0'); };
    const auto& version{package.version_};
    return text(version) && version != "." && version != ".." && !version.contains('/') && !version.contains('\\') &&
           text(package.packageDigest_) && text(package.signerKeyId_) && text(package.signerFingerprint_) &&
           text(package.manifestJson_);
}

Result<PluginSlots> slots_of(sqlite3* db, const domain::PluginId& id, const std::array<unsigned char, 32>& pin)
{
    if (id.value().empty() || id.value().contains('\0'))
        return failure(ErrorCode::InvalidArgument, "plugin.activation_id");
    const auto binding{activation_of(db, id)};
    if (!binding)
        return std::unexpected{binding.error()};
    if (!*binding || (**binding).pinnedKey_ != pin)
        return failure(ErrorCode::Forbidden, "plugin.slot_binding");
    auto rows{read_plugin_slots(db, id.value())};
    if (!rows)
        return sqlite_failure(rows.error(), "plugin.slot_read");
    PluginSlots slots;
    for (auto& [version, digest, signer, fingerprint, manifest] : *rows)
    {
        auto& slot{slots.active_ ? slots.previous_ : slots.active_};
        slot.emplace(std::move(version), std::move(digest), std::move(signer), std::move(fingerprint),
                     std::move(manifest));
        if (!valid_package(*slot))
            return failure(ErrorCode::IntegrityFailure, "plugin.slot_invalid");
    }
    return slots;
}
} /* namespace */

Result<PluginSlots> DatabaseService::load_plugin_slots(const domain::PluginId&              id,
                                                       const std::array<unsigned char, 32>& pin) const
{
    return transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) { return slots_of(db, id, pin); });
}

Result<void> DatabaseService::switch_plugin_version(const domain::PluginId&              id,
                                                    const std::array<unsigned char, 32>& pin,
                                                    const PluginSlots& expected, const PluginVersion& package,
                                                    PluginBinding binding)
{
    if (!valid_package(package) || id.value().empty() || id.value().contains('\0'))
        return failure(ErrorCode::InvalidArgument, "plugin.slot_package");
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<void> {
        if (binding == PluginBinding::FirstInstall)
        {
            /* en: An interrupted first install must not leave a pin or alter a pre-existing activation-only row.
             * zh_CN: 首装中断不能遗留公钥绑定，也不能改动已有的纯启停记录。 */
            const auto prior{activation_of(db, id)};
            if (!prior)
                return std::unexpected{prior.error()};
            if (*prior || expected.active_ || expected.previous_)
                return failure(ErrorCode::Conflict, "plugin.slot_stale");
            if (auto bound{write_activation(db, id, {pin, true})}; !bound)
                return bound;
        }
        const auto current{slots_of(db, id, pin)};
        if (!current)
            return std::unexpected{current.error()};
        if (*current != expected)
            return failure(ErrorCode::Conflict, "plugin.slot_stale");
        if (current->active_ == package)
            return {};

        /* en: Never overwrite existing versions, including rollback targets. Read both slots back before
         * commit so a conflicting digest or ignored write cannot publish a different package.
         * zh_CN: 不覆盖任何已有版本，包括回滚目标。提交前回读双槽，防止摘要冲突或写入被忽略时发布其他包。 */
        const auto now{
            std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
        const auto write = [&](const char* sql, std::initializer_list<std::string_view> fields) -> Result<void> {
            auto statement{prepare(db, sql, "plugin.slot_write")};
            if (!statement)
                return std::unexpected{statement.error()};
            auto* row{statement->get()};
            int   index{1};
            for (const auto field : fields)
                if (const auto code{
                        sqlite3_bind_text64(row, index++, field.data(), field.size(), SQLITE_TRANSIENT, SQLITE_UTF8)};
                    code != SQLITE_OK)
                    return sqlite_failure(code, "plugin.slot_bind");
            if (const auto code{sqlite3_bind_int64(row, index, now)}; code != SQLITE_OK)
                return sqlite_failure(code, "plugin.slot_bind");
            if (const auto code{sqlite3_step(row)}; code != SQLITE_DONE)
                return sqlite_failure(code, "plugin.slot_write");
            return {};
        };
        if (auto saved =
                write("INSERT INTO plugin_versions(plugin_id,version,package_path,package_digest,signer_key_id,"
                      "signer_public_key_fingerprint,manifest_json,trust_state,health_state,installed_at) "
                      "VALUES(?1,?2,'versions/'||?2||'/provider.zip',?3,?4,?5,?6,'Trusted','healthy',?7) "
                      "ON CONFLICT(plugin_id,version) DO NOTHING",
                      {id.value(), package.version_, package.packageDigest_, package.signerKeyId_,
                       package.signerFingerprint_, package.manifestJson_});
            !saved)
            return saved;
        if (auto saved = write(
                "UPDATE plugins SET previous_version=active_version,active_version=?2,package_digest=?3,"
                "signer_key_id=?4,manifest_json=?5,updated_at=?6 WHERE plugin_id=?1",
                {id.value(), package.version_, package.packageDigest_, package.signerKeyId_, package.manifestJson_});
            !saved)
            return saved;
        const auto saved{slots_of(db, id, pin)};
        if (!saved)
            return std::unexpected{saved.error()};
        if (saved->active_ != package || saved->previous_ != current->active_)
            return failure(ErrorCode::Conflict, "plugin.slot_unconfirmed");
        return {};
    });
}

Result<StorageValue> DatabaseService::get_plugin_storage(const PluginStorageScope& scope, std::string_view key) const
{
    return transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) -> Result<StorageValue> {
        auto rows{checked_storage(db, scope, key)};
        if (!rows)
            return std::unexpected{std::move(rows.error())};
        for (auto& row : *rows)
        {
            if (auto& value{std::get<2>(row)}; value)
                return std::move(value);
        }
        return StorageValue{};
    });
}

Result<std::vector<std::string>> DatabaseService::list_plugin_storage(const PluginStorageScope& scope,
                                                                      std::string_view          prefix) const
{
    return transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) -> Result<std::vector<std::string>> {
        auto rows{checked_storage(db, scope)};
        if (!rows)
            return std::unexpected{std::move(rows.error())};
        std::vector<std::string> keys;
        for (auto& row : *rows)
        {
            if (auto& key{std::get<0>(row)}; key && key->starts_with(prefix))
                keys.push_back(std::move(*key));
        }
        return keys;
    });
}

Result<void> DatabaseService::apply_plugin_storage(const PluginStorageScope&            scope,
                                                   std::span<const PluginStorageChange> changes)
{
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<void> {
        const auto initial{checked_storage(db, scope)};
        if (!initial)
            return std::unexpected{initial.error()};
        /* en: Views borrow the initial snapshot or input batch for this transaction. A missing key permits a
           zero-row delete; a silently ignored delete of an existing key must abort the batch.
           zh_CN: 视图在事务内借用初始快照或输入批次。缺键允许删除零行，已有键的删除若被静默忽略则须回滚整批。 */
        std::set<std::string_view> keys;
        for (const auto& row : *initial)
            if (const auto& key{std::get<0>(row)}; key)
                keys.insert(*key);
        for (const auto& change : changes)
        {
            const bool existed{keys.contains(change.key_)};
            if (auto written{change_storage(db, scope, change, existed)}; !written)
                return written;
            if (change.value_)
                keys.insert(change.key_);
            else
                keys.erase(change.key_);
        }
        /* en: Check actual final occupancy, not the sum of requests: overwrites, deletes and repeated keys count once.
           zh_CN: 核对最终实际占用而非请求大小之和，使覆盖、删除和重复键按最终结果计费。 */
        if (auto rows{checked_storage(db, scope)}; !rows)
            return std::unexpected{std::move(rows.error())};
        return {};
    });
}

namespace
{
constexpr std::string_view kLyricsIdentityPrefix{"{\"lrc\":["};
constexpr std::string_view kLyricsIdentitySuffix{"]}"};

std::string encode_media_identity(const std::optional<LocalLyricsIdentity>& lyrics)
{
    if (!lyrics)
        return "{}";
    return std::format("{}{},{},{},{}{}", kLyricsIdentityPrefix, lyrics->device_, lyrics->inode_, lyrics->size_,
                       lyrics->modifiedNs_, kLyricsIdentitySuffix);
}

std::optional<LocalLyricsIdentity> decode_media_identity(std::string_view json)
{
    if (!json.starts_with(kLyricsIdentityPrefix) || !json.ends_with(kLyricsIdentitySuffix) ||
        json.size() < kLyricsIdentityPrefix.size() + kLyricsIdentitySuffix.size())
        return std::nullopt;
    json.remove_prefix(kLyricsIdentityPrefix.size());
    json.remove_suffix(kLyricsIdentitySuffix.size());
    const auto          consume{[&](auto& field, bool last = false) {
        if (json.empty())
            return false;
        const auto* end{json.data() + json.size()};
        const auto  parsed{std::from_chars(json.data(), end, field)};
        if (parsed.ec != std::errc{} || (last ? parsed.ptr != end : parsed.ptr == end || *parsed.ptr != ','))
            return false;
        json.remove_prefix(static_cast<std::size_t>(parsed.ptr - json.data()) + (last ? 0U : 1U));
        return true;
    }};
    LocalLyricsIdentity lyrics;
    if (!consume(lyrics.device_) || !consume(lyrics.inode_) || !consume(lyrics.size_) ||
        !consume(lyrics.modifiedNs_, true))
        return std::nullopt;
    return lyrics;
}
} /* namespace */

Result<void> DatabaseService::prepare_lyrics_rollback()
{
    return transact(impl_->db_, TransactionMode::Write, [](sqlite3* db) -> Result<void> {
        /* en: Restore only the format this feature writes; never change primary audio identity or authorization.
           zh_CN: 仅还原本功能写入的格式，不改变主音频身份或授权。 */
        return write_rows(db, "lyrics.prepareRollback", "lyrics.bindRollback",
                          "UPDATE local_assets SET media_identity_json='{}' "
                          "WHERE substr(media_identity_json,1,length(?1))=?1",
                          kLyricsIdentityPrefix);
    });
}

Result<void> DatabaseService::stage_local_asset(domain::LocalAssetId asset, const domain::ProviderId& owner,
                                                const LocalAssetSelection& selection)
{
    if (owner.value().empty() || !selection.path_.is_absolute() || selection.path_.native().contains('\0') ||
        selection.deviceId_.empty() || selection.inode_.empty() ||
        std::cmp_greater(selection.size_, std::numeric_limits<std::int64_t>::max()))
        return failure(ErrorCode::InvalidArgument, "local_media.asset_selection_invalid");
    const auto id{asset.value().to_string()};
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<void> {
        const auto existing{read_local_asset_row(db, id)};
        if (!existing)
            return sqlite_failure(existing.error(), "local_media.asset_read_failed");
        if (*existing)
            return failure(ErrorCode::Conflict, "local_media.asset_exists");
        const auto now{
            std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
        return write_local_asset(
            db,
            "INSERT INTO local_assets(asset_id,provider_id,display_name,path_hint,device_id,inode,file_size,"
            "modified_ns,media_identity_json,authorization_state,created_at,updated_at) "
            "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,'staged',?10,?10)",
            id, owner.value(), selection.displayName_, selection.path_.native(), selection.deviceId_, selection.inode_,
            static_cast<std::int64_t>(selection.size_), selection.modifiedNs_, encode_media_identity(selection.lyrics_),
            now);
    });
}

Result<LocalAssetSelection> DatabaseService::load_active_local_asset(domain::LocalAssetId      asset,
                                                                     const domain::ProviderId& owner) const
{
    return transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) -> Result<LocalAssetSelection> {
        auto row{owned_local_asset(db, asset.value().to_string(), owner)};
        if (!row)
            return std::unexpected{std::move(row.error())};
        if (row->authorization_state != "active")
            return failure(ErrorCode::Forbidden, "local_media.asset_not_active");
        const std::filesystem::path path{row->path_hint};
        if (!path.is_absolute() || row->path_hint.contains('\0') || !row->device_id || row->device_id->empty() ||
            !row->inode || row->inode->empty() || !row->file_size || *row->file_size < 0 || !row->modified_ns ||
            row->content_fingerprint)
            return failure(ErrorCode::StorageFailure, "local_media.asset_identity_invalid");
        /* en: An unrecognized optional lyric identity must neither grant sibling access nor invalidate audio.
           zh_CN: 无法识别的可选歌词身份既不授予相邻文件访问，也不使音频授权失效。 */
        return LocalAssetSelection{path,
                                   std::move(row->display_name),
                                   std::move(*row->device_id),
                                   std::move(*row->inode),
                                   static_cast<std::uint64_t>(*row->file_size),
                                   *row->modified_ns,
                                   decode_media_identity(row->media_identity_json)};
    });
}

Result<bool> DatabaseService::local_asset_revoked(domain::LocalAssetId asset, const domain::ProviderId& owner) const
{
    return transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) {
        return owned_local_asset(db, asset.value().to_string(), owner).transform(is_revoked);
    });
}

Result<void> DatabaseService::change_local_asset(domain::LocalAssetId asset, const domain::ProviderId& owner,
                                                 LocalAssetChange change)
{
    const auto id{asset.value().to_string()};
    const auto mode{change == LocalAssetChange::Activate ? TransactionMode::ActivateAuthorization
                                                         : TransactionMode::Write};
    return transact(impl_->db_, mode, [&](sqlite3* db) -> Result<void> {
        const auto row{owned_local_asset(db, id, owner)};
        if (!row)
        {
            if (change == LocalAssetChange::DiscardStaged && row.error().code_ == ErrorCode::NotFound)
                return {};
            return std::unexpected{row.error()};
        }
        const bool staged{row->authorization_state == "staged"};
        const auto now{
            std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
        switch (change)
        {
        case LocalAssetChange::Activate:
            if (!staged)
                return failure(ErrorCode::InvalidState, "local_media.asset_not_staged");
            return write_local_asset(db,
                                     "UPDATE local_assets SET authorization_state='active',updated_at=?2 "
                                     "WHERE asset_id=?1",
                                     id, now);
        case LocalAssetChange::DiscardStaged:
            return staged ? write_local_asset(db, "DELETE FROM local_assets WHERE asset_id=?1", id) : Result<void>{};
        case LocalAssetChange::Revoke:
            if (is_revoked(*row))
                return {};
            return write_local_asset(db,
                                     "UPDATE local_assets SET authorization_state='revoked_pending',updated_at=?2 "
                                     "WHERE asset_id=?1",
                                     id, now);
        case LocalAssetChange::FinishRevocation:
            if (!is_revoked(*row))
                return failure(ErrorCode::InvalidState, "local_media.asset_not_revoked");
            if (row->authorization_state == "revoked")
                return {};
            return write_local_asset(
                db,
                "UPDATE local_assets SET authorization_state='revoked',path_hint='',"
                "display_name='',device_id=NULL,inode=NULL,file_size=NULL,modified_ns=NULL,"
                "content_fingerprint=NULL,media_identity_json='{}',updated_at=?2 WHERE asset_id=?1",
                id, now);
        }
        return failure(ErrorCode::InvalidArgument, "local_media.asset_change_invalid");
    });
}

} /* namespace tone_ferry::core::data */
