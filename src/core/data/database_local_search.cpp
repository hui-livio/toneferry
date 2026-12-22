module;

#include <sqlite3.h>

module ToneFerry.Core.Data;

import std;
import ToneFerry.Core.Domain;
import :Connection;
import :Repository;
import :LocalLibraryRows;

namespace tone_ferry::core::data
{
using namespace database_detail;

Result<LocalSearchPage> DatabaseService::search_local_sources(std::string_view query, std::uint32_t limit,
                                                              const domain::OperationContext&     request,
                                                              std::optional<domain::LocalAssetId> after) const
{
    if (auto active{request.check_active(domain::SteadyTimePoint::clock::now())}; !active)
        return std::unexpected{active.error()};
    if (!request.provider_ || request.provider_->value().empty() || request.account_)
        return failure(ErrorCode::Forbidden, "local_media.search_scope");
    if (!limit || limit > 100 || query.contains('\0') || query.find_first_not_of(" \t\n\r") == query.npos)
        return failure(ErrorCode::InvalidArgument, "local_media.search_arguments");

    auto result{transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) -> Result<LocalSearchPage> {
        /* en: A no-match scan may never yield a row. Scope the interrupt hooks to the read, before transaction cleanup.
         * zh_CN: 无匹配时扫描可能不返回任何行。中断回调只覆盖读取，在事务清理前移除。 */
        const ScopedHealthCallbacks callbacks{*db, request, {}};
        auto rows{read_local_search_rows(db, request.provider_->value(), after ? after->value().to_string() : "", query,
                                         limit + 1)};
        if (!rows)
            return sqlite_failure(rows.error(), "local_media.search_read");

        LocalSearchPage page;
        for (auto& [stable, title, album, artist] : *rows)
        {
            const auto id{domain::Uuid::parse(stable)};
            if (!id || id->to_string() != stable || title.empty() || title.contains('\0') || album.contains('\0') ||
                artist.contains('\0'))
                return failure(ErrorCode::StorageFailure, "local_media.search_row");
            const domain::LocalAssetId asset{*id};
            if (page.items_.empty() || page.items_.back().stableId_ != asset)
            {
                /* en: Resume after the last delivered ID so the lookahead source starts the next page.
                 * zh_CN: 从最后交付的标识之后续查，让预读来源成为下页首项。 */
                if (page.items_.size() == limit)
                {
                    page.next_ = page.items_.back().stableId_;
                    break;
                }
                auto& item{page.items_.emplace_back(LocalSearchItem{asset, std::move(title), {}, std::nullopt})};
                if (!album.empty())
                    item.album_.emplace(std::move(album));
            }
            if (!artist.empty())
                page.items_.back().artists_.push_back(std::move(artist));
        }
        return page;
    })};
    if (auto active{request.check_active(domain::SteadyTimePoint::clock::now())}; !active)
        return std::unexpected{active.error()};
    return result;
}
} /* namespace tone_ferry::core::data */
