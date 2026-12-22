module;

#include <cerrno>
#include <fcntl.h>
#include <linux/fs.h>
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
import :LocalQueueRows;
import :LocalAssetRows;
import :LocalLibraryRows;

namespace tone_ferry::core::data
{
using namespace database_detail;

Result<LocalQueueSnapshot> DatabaseService::load_local_queue() const
{
    return transact(impl_->db_, TransactionMode::Read, [](sqlite3* db) -> Result<LocalQueueSnapshot> {
        auto queue{read_local_queue(db)};
        if (!queue)
            return std::unexpected{std::move(queue.error())};
        return std::move(queue->snapshot_);
    });
}

namespace
{
/* en: Clear old ranks before assigning a permutation: SQLite enforces the unique index row by row.
 * zh_CN: 分配新排列前先清旧排名，因为 SQLite 逐行检查唯一索引。 */
Result<void> store_shuffle_order(sqlite3* db, std::span<const domain::QueueItemId> order)
{
    if (auto reset = edit_local_queue(db, "UPDATE queue_items SET shuffle_rank=NULL WHERE queue_id=?1"); !reset)
        return reset;
    std::int64_t rank{};
    for (const auto id : order)
        if (auto written =
                edit_local_queue(db, "UPDATE queue_items SET shuffle_rank=?3 WHERE queue_id=?1 AND item_id=?2",
                                 id.value().to_string(), rank++);
            !written)
            return written;
    return {};
}

std::vector<domain::QueueItemId> shuffle_order(const LocalQueueSnapshot& snapshot)
{
    auto items = snapshot.items_;
    std::ranges::sort(items, {}, &LocalQueueItem::shuffleRank_);
    return items | std::views::transform(&LocalQueueItem::id_) | std::ranges::to<std::vector>();
}
}  // namespace

Result<LocalQueueSnapshot> DatabaseService::update_local_playback_options(domain::PlaybackOptionsPatch patch,
                                                                          domain::AggregateRevision    expectedRevision,
                                                                          domain::SteadyTimePoint      deadline,
                                                                          domain::CancellationView     cancellation)
{
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<LocalQueueSnapshot> {
        if (auto active = check_queue_write(deadline, cancellation); !active)
            return std::unexpected{active.error()};
        auto before = read_local_queue(db);
        if (!before)
            return std::unexpected{before.error()};
        auto& snapshot = before->snapshot_;
        if (snapshot.revision_ != expectedRevision)
            return failure(ErrorCode::Conflict, "queue.conflict");
        const auto options = domain::apply_playback_options(snapshot.options_, patch);
        if (!options)
            return std::unexpected{options.error()};
        if (*options == snapshot.options_)
            return std::move(snapshot);
        const bool modeChange =
            options->repeat_ != snapshot.options_.repeat_ || options->shuffle_ != snapshot.options_.shuffle_;
        if (modeChange && expectedRevision >= std::numeric_limits<std::int64_t>::max())
            return failure(ErrorCode::StorageFailure, "queue.revisionOverflow");
        const auto next = expectedRevision + modeChange;
        const auto mode = options->repeat_ == domain::RepeatMode::All   ? "all"
                          : options->repeat_ == domain::RepeatMode::One ? "one"
                                                                        : "off";
        if (auto written = edit_local_queue(
                db,
                "INSERT INTO "
                "queue_state(queue_id,revision,repeat_mode,shuffle,volume,muted,last_nonzero_volume,updated_at) "
                "VALUES(?1,?2,?3,?4,?5,?6,?7,?8) ON CONFLICT(queue_id) DO UPDATE SET "
                "revision=excluded.revision,repeat_mode=excluded.repeat_mode,"
                "shuffle=excluded.shuffle,volume=excluded.volume,muted=excluded.muted,last_nonzero_volume=excluded."
                "last_nonzero_volume,updated_at=excluded.updated_at",
                next, std::string_view{mode}, options->shuffle_, options->volume_, options->muted_,
                options->lastNonzeroVolume_, wall_time_ms());
            !written)
            return std::unexpected{written.error()};
        if (options->shuffle_ != snapshot.options_.shuffle_)
        {
            std::vector<domain::QueueItemId> order;
            if (options->shuffle_)
            {
                order = snapshot.items_ | std::views::transform(&LocalQueueItem::id_) | std::ranges::to<std::vector>();
                auto first = order.begin();
                if (snapshot.current_)
                {
                    std::iter_swap(first, std::ranges::find(order, *snapshot.current_));
                    ++first;
                }
                std::mt19937 random{std::random_device{}()};
                std::shuffle(first, order.end(), random);
            }
            if (auto stored = store_shuffle_order(db, order); !stored)
                return std::unexpected{stored.error()};
        }
        auto saved = read_local_queue(db);
        if (!saved)
            return std::unexpected{saved.error()};
        if (saved->snapshot_.options_ != *options || saved->snapshot_.revision_ != next)
            return failure(ErrorCode::StorageFailure, "queue.write");
        if (auto active = check_queue_write(deadline, cancellation); !active)
            return std::unexpected{active.error()};
        return std::move(saved->snapshot_);
    });
}

namespace
{
Result<LocalQueueSelection> favorite_route(sqlite3* db, domain::TrackId track, const domain::ProviderId& owner)
{
    auto rows = read_favorite_route(db, track.value().to_string(), owner.value());
    if (!rows)
        return sqlite_failure(rows.error(), "library.read");
    if (rows->empty())
        return failure(ErrorCode::NotFound, "library.favoriteSourceMissing");
    auto& [source, asset] = rows->front();
    const auto id         = domain::Uuid::parse(source);
    if (!id || id->to_string() != source)
        return failure(ErrorCode::StorageFailure, "library.sourceId");
    return LocalQueueSelection{domain::SourceId{*id}, owner, std::move(asset)};
}
} /* namespace */

Result<LocalQueueSelection> DatabaseService::local_favorite_source(domain::TrackId           track,
                                                                   const domain::ProviderId& owner) const
{
    return transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) { return favorite_route(db, track, owner); });
}

Result<LocalQueueSnapshot> DatabaseService::reselect_local_favorite(domain::TrackId track, domain::LocalAssetId asset,
                                                                    const domain::ProviderId&       owner,
                                                                    domain::AggregateRevision       expectedRevision,
                                                                    const domain::OperationContext& request)
{
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<LocalQueueSnapshot> {
        if (auto active = request.check_active(domain::SteadyTimePoint::clock::now()); !active)
            return std::unexpected{active.error()};
        auto queue = read_local_queue(db);
        if (!queue)
            return std::unexpected{queue.error()};
        if (queue->snapshot_.revision_ != expectedRevision)
            return failure(ErrorCode::Conflict, "queue.conflict");
        const auto id = asset.value().to_string();
        /* en: Append a binding, never rewrite the source of an existing queue item or saved checkpoint.
         * zh_CN: 只追加来源，不改写已有队列项或检查点对应的来源。 */
        auto saved = write_queue_rows(
            db,
            "INSERT INTO "
            "track_sources(source_id,track_id,provider_id,stable_id,quality_json,match_json,capabilities_json,"
            "availability,revision,updated_at) "
            "SELECT ?1,f.track_id,a.provider_id,a.asset_id,'{}','{}','{}','available',0,?4 FROM favorites f JOIN "
            "local_assets a "
            "ON a.asset_id=?1 AND a.provider_id=?3 AND a.authorization_state='active' WHERE f.track_id=?2",
            id, track.value().to_string(), owner.value(), wall_time_ms());
        if (!saved)
            return std::unexpected{saved.error()};
        if (sqlite3_changes(db) != 1)
            return failure(ErrorCode::NotFound, "library.favoriteSourceMissing");
        if (auto active = request.check_active(domain::SteadyTimePoint::clock::now()); !active)
            return std::unexpected{active.error()};
        return std::move(queue->snapshot_);
    });
}

namespace
{
Result<void> insert_queue_row(sqlite3* db, const LocalQueueItem& item, domain::LocalAssetId asset,
                              domain::SourceId source, const domain::ProviderId& owner, bool favorite, bool reuse,
                              std::int64_t index, std::int64_t now, const LocalTrackMetadata& tags)
{
    const auto itemId{item.id_.value().to_string()};
    const auto trackId{item.track_.value().to_string()};
    const auto sourceId{source.value().to_string()};
    const auto assetId{asset.value().to_string()};
    const auto grant{owned_local_asset(db, assetId, owner)};
    if (!grant)
        return std::unexpected{grant.error()};
    if (grant->authorization_state != "active")
        return failure(ErrorCode::Forbidden, "local_media.asset_not_active");
    if (favorite)
    {
        auto latest = favorite_route(db, item.track_, owner);
        if (!latest)
            return std::unexpected{latest.error()};
        if (latest->source_ != source || latest->stableId_ != assetId)
            return failure(ErrorCode::Conflict, "library.favoriteSourceChanged");
    }
    else if (!reuse)
    {
        /* en: Keep the authorized filename as fallback only. Tags and source must commit together.
         * zh_CN: 授权文件名仅作标题回退。元数据与来源必须一同提交。 */
        const auto& title{tags.title_.empty() ? grant->display_name : tags.title_};
        if (auto written{
                write_queue_rows(db,
                                 "INSERT INTO tracks(track_id,title,album_title,version_json,created_at,updated_at) "
                                 "VALUES(?1,?2,NULLIF(?3,''),'{}',?4,?4)",
                                 trackId, title, tags.album_, now)};
            !written)
            return std::unexpected{std::move(written.error())};
        std::int64_t position{};
        for (const auto& artist : tags.artists_)
        {
            if (auto written{write_queue_rows(db,
                                              "INSERT INTO track_artists(track_id,artist_index,display_name) "
                                              "VALUES(?1,?2,?3)",
                                              trackId, position++, artist)};
                !written)
                return std::unexpected{std::move(written.error())};
        }
        if (auto written{write_queue_rows(
                db,
                "INSERT INTO track_sources(source_id,track_id,provider_id,stable_id,quality_json,match_json,"
                "capabilities_json,availability,revision,updated_at) "
                "VALUES(?1,?2,?3,?4,'{}','{}','{}','available',0,?5)",
                sourceId, trackId, owner.value(), assetId, now)};
            !written)
            return std::unexpected{std::move(written.error())};
    }
    if (auto written{edit_local_queue(
            db,
            "INSERT INTO queue_items(queue_id,item_id,track_id,selected_source_id,origin,position,added_at) "
            "VALUES(?1,?2,?3,?4,'local',?5,?6)",
            itemId, trackId, sourceId, index, now)};
        !written)
        return std::unexpected{std::move(written.error())};
    return {};
}
} /* namespace */

namespace
{
Result<LocalQueueSnapshot> insert_queue_batch(sqlite3* db, const LocalQueueItem& item, domain::LocalAssetId asset,
                                              domain::SourceId source, const domain::ProviderId& owner,
                                              domain::AggregateRevision expectedRevision,
                                              domain::SteadyTimePoint deadline, domain::CancellationView cancellation,
                                              LocalQueueInsertMode                  mode,
                                              std::span<const domain::LocalAssetId> following,
                                              std::span<const LocalTrackMetadata> metadata, bool reuse)
{
    const bool favorite{mode == LocalQueueInsertMode::PlayFavorite || mode == LocalQueueInsertMode::AppendFavorite};
    const auto previous{read_local_queue(db)};
    if (!previous)
        return std::unexpected{previous.error()};
    const auto& snapshot{previous->snapshot_};
    if (snapshot.revision_ != expectedRevision)
        return failure(ErrorCode::Conflict, "queue.conflict");
    if (expectedRevision >= std::numeric_limits<std::int64_t>::max())
        return failure(ErrorCode::StorageFailure, "queue.revisionOverflow");
    const auto next{expectedRevision + 1};
    if (auto active{check_queue_write(deadline, cancellation)}; !active)
        return std::unexpected{std::move(active.error())};
    const bool selectItem{mode == LocalQueueInsertMode::PlayNow || mode == LocalQueueInsertMode::PlayFavorite};
    auto       index{static_cast<std::int64_t>(snapshot.items_.size())};
    if (mode != LocalQueueInsertMode::Append && mode != LocalQueueInsertMode::AppendFavorite && snapshot.current_)
        index =
            std::ranges::find(snapshot.items_, *snapshot.current_, &LocalQueueItem::id_) - snapshot.items_.begin() + 1;
    const auto now{
        std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
    const auto itemId{item.id_.value().to_string()};
    /* en: Only selecting a new current item invalidates its predecessor's checkpoint.
         * zh_CN: 只有选中新当前项时才清除旧项的检查点。 */
    if (selectItem)
        if (auto cleared{edit_local_queue(db, "DELETE FROM queue_resume_checkpoint WHERE queue_id=?1")}; !cleared)
            return std::unexpected{std::move(cleared.error())};
    if (auto state{edit_local_queue(
            db,
            "INSERT INTO "
            "queue_state(queue_id,revision,current_item_id,repeat_mode,shuffle,volume,muted,updated_at) "
            "VALUES(?1,?2,NULL,'off',0,1.0,0,?3) ON CONFLICT(queue_id) DO UPDATE SET "
            "current_item_id=CASE WHEN ?4 THEN NULL ELSE queue_state.current_item_id END,"
            "revision=excluded.revision,updated_at=excluded.updated_at",
            next, now, static_cast<int>(selectItem))};
        !state)
        return std::unexpected{std::move(state.error())};
    if (sqlite3_changes(db) != 1)
        return failure(ErrorCode::InvalidState, "queue.protectedState");
    /* en: Make one gap for the whole selection. A negative temporary position avoids collisions
         * while SQLite checks the unique index on each row, including during the second update.
         * zh_CN: 为整组选件一次腾出连续位置。临时负序号避免 SQLite 在两次逐行更新中触发唯一索引冲突。 */
    const auto tailSize{static_cast<std::int64_t>(following.size())};
    if (auto moved{edit_local_queue(
            db, "UPDATE queue_items SET position=-position-1 WHERE queue_id=?1 AND position>=?2", index)};
        !moved)
        return std::unexpected{std::move(moved.error())};
    if (auto moved{edit_local_queue(db, "UPDATE queue_items SET position=-position+?2 WHERE queue_id=?1 AND position<0",
                                    tailSize)};
        !moved)
        return std::unexpected{std::move(moved.error())};
    std::vector<LocalQueueItem> batch{item};
    for (std::size_t i{}; i < following.size(); ++i)
        batch.emplace_back(domain::QueueItemId{domain::Uuid::random_v4()}, domain::TrackId{domain::Uuid::random_v4()});
    const LocalTrackMetadata emptyTags{};
    for (std::size_t i{}; i < batch.size(); ++i)
    {
        if (auto active{check_queue_write(deadline, cancellation)}; !active)
            return std::unexpected{std::move(active.error())};
        const auto selectedAsset{i == 0 ? asset : following[i - 1]};
        const auto selectedSource{i == 0 ? source : domain::SourceId{selectedAsset.value()}};
        auto       added{insert_queue_row(db, batch[i], selectedAsset, selectedSource, owner, favorite, reuse,
                                          index + static_cast<std::int64_t>(i), now,
                                          metadata.empty() ? emptyTags : metadata[i])};
        if (!added)
            return std::unexpected{std::move(added.error())};
    }
    if (snapshot.options_.shuffle_)
    {
        auto order = shuffle_order(snapshot);
        auto at    = order.end();
        if (snapshot.current_)
        {
            at = std::next(std::ranges::find(order, *snapshot.current_));
            if (mode == LocalQueueInsertMode::Append || mode == LocalQueueInsertMode::AppendFavorite)
            {
                std::mt19937 random{std::random_device{}()};
                at += std::uniform_int_distribution<std::ptrdiff_t>{0, order.end() - at}(random);
            }
        }
        order.insert_range(at, batch | std::views::transform(&LocalQueueItem::id_));
        if (auto stored = store_shuffle_order(db, order); !stored)
            return std::unexpected{stored.error()};
    }
    if (selectItem)
        if (auto selected{edit_local_queue(db, "UPDATE queue_state SET current_item_id=?2 WHERE queue_id=?1", itemId)};
            !selected)
            return std::unexpected{std::move(selected.error())};
    auto saved{read_local_queue(db)};
    if (!saved)
        return std::unexpected{saved.error()};
    auto items{snapshot.items_};
    items.insert(items.begin() + index, batch.begin(), batch.end());
    const auto& result{saved->snapshot_};
    if (result.revision_ != next || result.current_ != (selectItem ? std::optional{item.id_} : snapshot.current_) ||
        result.items_ != items || (selectItem && result.checkpoint_))
        return failure(ErrorCode::StorageFailure, "queue.write");
    for (std::size_t i{}; i < batch.size(); ++i)
    {
        const auto& row{result.items_[static_cast<std::size_t>(index) + i]};
        const auto  selectedAsset{i == 0 ? asset : following[i - 1]};
        const auto  selectedSource{i == 0 ? source : domain::SourceId{selectedAsset.value()}};
        if (row.unavailable_ || !row.selection_ || row.selection_->source_ != selectedSource ||
            row.selection_->provider_ != owner || row.selection_->stableId_ != selectedAsset.value().to_string())
            return failure(ErrorCode::StorageFailure, "queue.write");
    }
    if (auto active{check_queue_write(deadline, cancellation)}; !active)
        return std::unexpected{std::move(active.error())};
    return std::move(saved->snapshot_);
}
} /* namespace */

Result<LocalQueueSnapshot> DatabaseService::play_local_source(domain::LocalAssetId stable, domain::QueueItemId item,
                                                              domain::AggregateRevision       expected,
                                                              const domain::OperationContext& current)
{
    if (auto active{current.check_active(domain::SteadyTimePoint::clock::now())}; !active)
        return std::unexpected{active.error()};
    if (!current.provider_ || current.provider_->value().empty() || current.account_)
        return failure(ErrorCode::Forbidden, "local_media.search_scope");
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<LocalQueueSnapshot> {
        /* en: Resolve only the selected source, never a favorite or another version of the track.
         * insert_queue_row rechecks active ownership under this same write lock.
         * zh_CN: 只解析选中的原始来源，不改用收藏或其他版本。insert_queue_row 在同一写锁内复核活动授权。 */
        const auto rows{read_local_source_route(db, stable.value().to_string(), current.provider_->value())};
        if (!rows)
            return sqlite_failure(rows.error(), "local_media.search_read");
        if (rows->empty())
            return failure(ErrorCode::NotFound, "local_media.source_missing");
        const auto& [track, source]{rows->front()};
        const auto trackId{domain::Uuid::parse(track)};
        const auto sourceId{domain::Uuid::parse(source)};
        if (rows->size() != 1 || !trackId || !sourceId || trackId->to_string() != track ||
            sourceId->to_string() != source)
            return failure(ErrorCode::StorageFailure, "local_media.search_row");
        return insert_queue_batch(db, LocalQueueItem{item, domain::TrackId{*trackId}}, stable,
                                  domain::SourceId{*sourceId}, *current.provider_, expected, current.deadline_,
                                  current.cancellation_.observe(), LocalQueueInsertMode::PlayNow, {}, {}, true);
    });
}

Result<LocalQueueSnapshot>
DatabaseService::insert_local_playback(const LocalQueueItem& item, domain::LocalAssetId asset, domain::SourceId source,
                                       const domain::ProviderId& owner, domain::AggregateRevision expectedRevision,
                                       domain::SteadyTimePoint deadline, domain::CancellationView cancellation,
                                       LocalQueueInsertMode mode, std::span<const domain::LocalAssetId> following,
                                       std::span<const LocalTrackMetadata> metadata)
{
    const auto validField{[](std::string_view field) { return field.size() <= 1024 && !field.contains('\0'); }};
    if ((!metadata.empty() && metadata.size() != following.size() + 1) ||
        !std::ranges::all_of(metadata, [&](const LocalTrackMetadata& tags) {
            return validField(tags.title_) && validField(tags.album_) && tags.artists_.size() <= 32 &&
                   std::ranges::all_of(tags.artists_,
                                       [&](const auto& name) { return !name.empty() && validField(name); });
        }))
        return failure(ErrorCode::InvalidArgument, "queue.invalidMetadata");
    if (!following.empty() && mode != LocalQueueInsertMode::PlayNow)
        return failure(ErrorCode::InvalidArgument, "queue.invalidBatch");
    const bool favorite{mode == LocalQueueInsertMode::PlayFavorite || mode == LocalQueueInsertMode::AppendFavorite};
    if (!favorite && mode != LocalQueueInsertMode::PlayNow && mode != LocalQueueInsertMode::Next &&
        mode != LocalQueueInsertMode::Append)
        return failure(ErrorCode::InvalidArgument, "queue.invalidInsertMode");
    if (auto active{check_queue_write(deadline, cancellation)}; !active)
        return std::unexpected{std::move(active.error())};
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) {
        return insert_queue_batch(db, item, asset, source, owner, expectedRevision, deadline, cancellation, mode,
                                  following, metadata, false);
    });
}

Result<LocalQueueSnapshot> DatabaseService::clear_local_queue(domain::AggregateRevision expectedRevision,
                                                              domain::SteadyTimePoint   deadline,
                                                              domain::CancellationView  cancellation)
{
    if (auto active{check_queue_write(deadline, cancellation)}; !active)
        return std::unexpected{std::move(active.error())};
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<LocalQueueSnapshot> {
        if (expectedRevision >= std::numeric_limits<std::int64_t>::max())
            return failure(ErrorCode::StorageFailure, "queue.revisionOverflow");
        /* en: Guard the whole deletion with the confirmed revision before touching any rows.
         * zh_CN: 在删除任何行之前，先用用户确认的修订号保护整次清空。 */
        if (auto updated = edit_local_queue(
                db, "UPDATE queue_state SET revision=revision+1,updated_at=?2 WHERE queue_id=?1 AND revision=?3",
                wall_time_ms(), expectedRevision);
            !updated)
            return std::unexpected{std::move(updated.error())};
        if (sqlite3_changes(db) != 1)
            return failure(ErrorCode::Conflict, "queue.conflict");
        for (const auto sql : {"DELETE FROM queue_resume_checkpoint WHERE queue_id=?1",
                               "UPDATE queue_state SET current_item_id=NULL WHERE queue_id=?1",
                               "DELETE FROM queue_items WHERE queue_id=?1"})
            if (auto result{edit_local_queue(db, sql)}; !result)
                return std::unexpected{std::move(result.error())};
        auto saved{read_local_queue(db)};
        if (!saved)
            return std::unexpected{std::move(saved.error())};
        if (saved->snapshot_.revision_ != expectedRevision + 1 || saved->snapshot_.current_ ||
            !saved->snapshot_.items_.empty())
            return failure(ErrorCode::StorageFailure, "queue.write");
        if (auto active{check_queue_write(deadline, cancellation)}; !active)
            return std::unexpected{std::move(active.error())};
        return std::move(saved->snapshot_);
    });
}

Result<LocalQueueSnapshot> DatabaseService::edit_local_queue_selection(std::optional<domain::QueueItemId> current,
                                                                       std::optional<domain::QueueItemId> removed,
                                                                       domain::AggregateRevision expectedRevision,
                                                                       domain::SteadyTimePoint   deadline,
                                                                       domain::CancellationView  cancellation)
{
    if (auto active{check_queue_write(deadline, cancellation)}; !active)
        return std::unexpected{std::move(active.error())};
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<LocalQueueSnapshot> {
        auto previous{read_local_queue(db)};
        if (!previous)
            return std::unexpected{std::move(previous.error())};
        auto& snapshot{previous->snapshot_};
        if (snapshot.revision_ != expectedRevision)
            return failure(ErrorCode::Conflict, "queue.conflict");
        const auto removedRow{std::ranges::find(snapshot.items_, removed, &LocalQueueItem::id_)};
        if ((removed && removedRow == snapshot.items_.end()) ||
            (current && (current == removed ||
                         std::ranges::find(snapshot.items_, *current, &LocalQueueItem::id_) == snapshot.items_.end())))
            return failure(ErrorCode::InvalidArgument, "queue.itemNotFound");
        if (snapshot.current_ == current && !removed)
            return std::move(snapshot);
        if (expectedRevision >= std::numeric_limits<std::int64_t>::max())
            return failure(ErrorCode::StorageFailure, "queue.revisionOverflow");
        if (auto active{check_queue_write(deadline, cancellation)}; !active)
            return std::unexpected{std::move(active.error())};
        if (snapshot.current_ != current)
            if (auto cleared{edit_local_queue(db, "DELETE FROM queue_resume_checkpoint WHERE queue_id=?1")}; !cleared)
                return std::unexpected{std::move(cleared.error())};
        const auto next{expectedRevision + 1};
        const auto updated{
            edit_local_queue(db,
                             "UPDATE queue_state SET current_item_id=NULLIF(?2,''),revision=?3,updated_at=?4 "
                             "WHERE queue_id=?1",
                             current ? current->value().to_string() : std::string{}, next, wall_time_ms())};
        if (!updated)
            return std::unexpected{std::move(updated.error())};
        if (sqlite3_changes(db) != 1)
            return failure(ErrorCode::InvalidState, "queue.protectedState");
        if (removed)
        {
            const auto index{removedRow - snapshot.items_.begin()};
            if (auto deleted{edit_local_queue(db, "DELETE FROM queue_items WHERE queue_id=?1 AND item_id=?2",
                                              removed->value().to_string())};
                !deleted)
                return std::unexpected{std::move(deleted.error())};
            /* en: Two passes avoid collisions with the old positive positions during compaction.
             * zh_CN: 分两次更新，避免压紧位置时与旧的正值冲突。 */
            if (auto shifted{edit_local_queue(
                    db, "UPDATE queue_items SET position=-position WHERE queue_id=?1 AND position>?2", index)};
                !shifted)
                return std::unexpected{std::move(shifted.error())};
            if (auto packed{edit_local_queue(
                    db, "UPDATE queue_items SET position=-position-1 WHERE queue_id=?1 AND position<0")};
                !packed)
                return std::unexpected{std::move(packed.error())};
            snapshot.items_.erase(removedRow);
        }
        auto saved{read_local_queue(db)};
        if (!saved)
            return std::unexpected{std::move(saved.error())};
        if (saved->snapshot_.revision_ != next || saved->snapshot_.current_ != current ||
            saved->snapshot_.items_ != snapshot.items_)
            return failure(ErrorCode::StorageFailure, "queue.write");
        if (auto active{check_queue_write(deadline, cancellation)}; !active)
            return std::unexpected{std::move(active.error())};
        return std::move(saved->snapshot_);
    });
}

Result<void> DatabaseService::save_local_queue_checkpoint(const LocalQueueItem&                      item,
                                                          domain::AggregateRevision                  expectedRevision,
                                                          const std::optional<LocalQueueCheckpoint>& checkpoint,
                                                          domain::SteadyTimePoint                    deadline,
                                                          domain::CancellationView                   cancellation)
{
    const auto active{[&]() -> Result<void> {
        if (cancellation.is_cancelled())
            return failure(ErrorCode::Cancelled, "queue.checkpointCancelled");
        if (domain::SteadyTimePoint::clock::now() >= deadline)
            return failure(ErrorCode::DeadlineExceeded, "queue.checkpointDeadline");
        return {};
    }};
    if (auto status{active()}; !status)
        return status;
    if (checkpoint)
    {
        const auto& edition{checkpoint->edition_};
        const auto  position{checkpoint->positionMs_};
        const bool  full{edition.extent_ == domain::MediaExtent::FullTrack && !edition.previewEndMs_};
        const bool  preview{edition.extent_ == domain::MediaExtent::Preview && edition.previewEndMs_ >= position};
        if (!edition.version_ || !position || !(full || preview))
            return failure(ErrorCode::InvalidArgument, "queue.invalidCheckpoint");
    }
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<void> {
        if (auto status{active()}; !status)
            return status;
        const auto previous{read_local_queue(db)};
        if (!previous)
            return std::unexpected{previous.error()};
        const auto& snapshot{previous->snapshot_};
        /* en: Check the item and revision under the write lock, including when clearing an old position.
         * zh_CN: 持写锁校验当前项和修订号，清除旧位置也不例外。 */
        if (snapshot.revision_ != expectedRevision || snapshot.current_ != item.id_ ||
            std::ranges::find(snapshot.items_, item) == snapshot.items_.end())
            return failure(ErrorCode::Conflict, "queue.conflict");
        if (checkpoint)
        {
            const auto& [source, edition, position]{*checkpoint};
            const auto written{edit_local_queue(
                db,
                "INSERT INTO queue_resume_checkpoint(queue_id,item_id,track_id,source_id,variant_id,media_version_id,"
                "extent,preview_end_ms,position_ms) "
                "SELECT ?1,?2,?3,source_id,NULLIF(?5,''),?6,?7,NULLIF(?8,0),?9 FROM track_sources "
                "WHERE source_id=?4 AND track_id=?3 ON CONFLICT(queue_id) DO UPDATE SET "
                "item_id=excluded.item_id,track_id=excluded.track_id,source_id=excluded.source_id,"
                "variant_id=excluded.variant_id,media_version_id=excluded.media_version_id,extent=excluded.extent,"
                "preview_end_ms=excluded.preview_end_ms,position_ms=excluded.position_ms",
                item.id_.value().to_string(), item.track_.value().to_string(), source.value().to_string(),
                edition.variant_ ? edition.variant_->value().to_string() : std::string{},
                edition.version_->value().to_string(),
                std::string{edition.extent_ == domain::MediaExtent::FullTrack ? "full" : "preview"},
                edition.previewEndMs_.value_or(0), position)};
            if (!written)
                return written;
            if (sqlite3_changes(db) != 1)
                return failure(ErrorCode::Conflict, "queue.checkpointSourceChanged");
        }
        else if (auto cleared{edit_local_queue(db, "DELETE FROM queue_resume_checkpoint WHERE queue_id=?1")}; !cleared)
            return cleared;
        return active();
    });
}

Result<domain::AggregateRevision> DatabaseService::replace_local_queue(std::span<const LocalQueueItem>    items,
                                                                       std::optional<domain::QueueItemId> current,
                                                                       domain::AggregateRevision expectedRevision)
{
    std::set<std::string> ids;
    for (const auto& item : items)
    {
        /* en: Name the pair to avoid clang-tidy 23.1.5 crashing when it analyzes a member of the temporary.
         * zh_CN: 为返回的 pair 命名，避免 clang-tidy 23.1.5 分析临时对象的成员时崩溃。 */
        const auto insertion{ids.insert(item.id_.value().to_string())};
        if (!insertion.second)
            return failure(ErrorCode::InvalidArgument, "queue.duplicateItem");
    }
    if (current && !ids.contains(current->value().to_string()))
        return failure(ErrorCode::InvalidArgument, "queue.currentNotInQueue");
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<domain::AggregateRevision> {
        const auto previous{read_local_queue(db)};
        if (!previous)
            return std::unexpected{previous.error()};
        if (previous->snapshot_.revision_ != expectedRevision)
            return failure(ErrorCode::Conflict, "queue.conflict");
        if (previous->protectedState_)
            return failure(ErrorCode::InvalidState, "queue.protectedState");
        if (expectedRevision == std::numeric_limits<std::int64_t>::max())
            return failure(ErrorCode::StorageFailure, "queue.revisionOverflow");
        const auto next{static_cast<std::int64_t>(expectedRevision + 1)};
        const auto now{
            std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
        std::map<std::string, domain::TrackId> existing;
        for (const auto& item : previous->snapshot_.items_)
            existing.emplace(item.id_.value().to_string(), item.track_);
        const auto state{edit_local_queue(
            db,
            "INSERT INTO queue_state(queue_id,revision,current_item_id,repeat_mode,shuffle,volume,muted,updated_at) "
            "VALUES(?1,?2,NULL,'off',0,1.0,0,?3) ON CONFLICT(queue_id) DO UPDATE SET "
            "current_item_id=NULL,revision=excluded.revision,updated_at=excluded.updated_at",
            next, now)};
        if (!state)
            return std::unexpected{state.error()};
        /* en: Move old positions aside to satisfy SQLite's row-by-row uniqueness check. Retained item IDs
         * keep their original source and metadata; only the order changes.
         * zh_CN: 将原位置移到负数以满足 SQLite 逐行唯一性检查。保留项只改变顺序，来源和元数据不变。 */
        if (auto moved{edit_local_queue(db, "UPDATE queue_items SET position=-position-1 WHERE queue_id=?1")}; !moved)
            return std::unexpected{std::move(moved.error())};
        std::int64_t position{};
        for (const auto& item : items)
        {
            const auto id{item.id_.value().to_string()};
            const auto old{existing.find(id)};
            if (old != existing.end() && old->second != item.track_)
                return failure(ErrorCode::InvalidArgument, "queue.itemTrackChanged");
            const auto written{
                old != existing.end()
                    ? edit_local_queue(db, "UPDATE queue_items SET position=?3 WHERE queue_id=?1 AND item_id=?2", id,
                                       position)
                    : edit_local_queue(db,
                                       "INSERT INTO queue_items(queue_id,item_id,track_id,origin,position,added_at) "
                                       "VALUES(?1,?2,?3,'local',?4,?5)",
                                       id, item.track_.value().to_string(), position, now)};
            if (!written)
                return std::unexpected{written.error()};
            ++position;
        }
        if (auto removed{edit_local_queue(db, "DELETE FROM queue_items WHERE queue_id=?1 AND position<0")}; !removed)
            return std::unexpected{std::move(removed.error())};
        if (current)
        {
            if (auto selected{edit_local_queue(db, "UPDATE queue_state SET current_item_id=?2 WHERE queue_id=?1",
                                               current->value().to_string())};
                !selected)
                return std::unexpected{std::move(selected.error())};
        }
        const auto saved{read_local_queue(db)};
        if (!saved)
            return std::unexpected{saved.error()};
        if (const auto& snapshot{saved->snapshot_}; !std::cmp_equal(snapshot.revision_, next) ||
                                                    snapshot.current_ != current ||
                                                    !std::ranges::equal(snapshot.items_, items))
            return failure(ErrorCode::StorageFailure, "queue.write");
        return static_cast<domain::AggregateRevision>(next);
    });
}

} /* namespace tone_ferry::core::data */
