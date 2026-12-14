#include <cstdlib>
#include <iostream>

import std;
import ToneFerry.Core.Data;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.InstanceLock;

namespace
{
namespace data = tone_ferry::core::data;
namespace fs   = std::filesystem;

std::optional<fs::path> data_directory()
{
    if (const auto* xdgDataHome{std::getenv("XDG_DATA_HOME")}; xdgDataHome && *xdgDataHome)
    {
        const fs::path directory{xdgDataHome};
        if (directory.is_absolute())
        {
            return directory / "toneferry";
        }
    }
    if (const auto* home{std::getenv("HOME")}; home && *home)
    {
        const fs::path directory{home};
        if (directory.is_absolute())
        {
            return directory / ".local" / "share" / "toneferry";
        }
    }
    return std::nullopt;
}

void usage(std::ostream& output)
{
    output << "Usage\n"
           << "  toneferry-db backup\n"
           << "  toneferry-db restore <backup-path>\n"
           << "  toneferry-db prepare-lyrics-rollback\n";
}

int report(const char* operation, const tone_ferry::core::domain::ServiceError& error)
{
    std::cerr << "ToneFerry database " << operation << " failed " << error.messageKey_ << '\n';
    return EXIT_FAILURE;
}
} /* namespace */

int main(int argc, char** argv)
{
    const std::string_view command{argc >= 2 ? argv[1] : ""};
    const bool             backup{command == "backup" && argc == 2};
    const bool             restore{command == "restore" && argc == 3};
    const bool             lyricsRollback{command == "prepare-lyrics-rollback" && argc == 2};
    if (!backup && !restore && !lyricsRollback)
    {
        usage(std::cerr);
        return EXIT_FAILURE;
    }

    const auto directory{data_directory()};
    if (!directory)
    {
        std::cerr << "ToneFerry database maintenance requires an absolute user data directory\n";
        return EXIT_FAILURE;
    }
    const auto lock{tone_ferry::platform::arch::InstanceLock::acquire(*directory)};
    if (!lock)
    {
        return report("lock", lock.error());
    }

    if (backup || lyricsRollback)
    {
        auto service{data::DatabaseService::open(*directory)};
        if (!service)
        {
            return report("open", service.error());
        }
        const auto saved{(*service)->create_backup()};
        if (!saved)
            return report("backup", saved.error());
        std::cout << "Backup created at " << saved->string() << '\n';
        if (lyricsRollback)
        {
            if (auto prepared{(*service)->prepare_lyrics_rollback()}; !prepared)
                return report("lyrics rollback", prepared.error());
            std::cout << "Local LRC associations cleared; audio grants and offsets were left unchanged\n";
        }
        return EXIT_SUCCESS;
    }

    std::error_code error;
    const auto      source{fs::absolute(argv[2], error)};
    if (error)
    {
        std::cerr << "ToneFerry database restore requires a valid backup path\n";
        return EXIT_FAILURE;
    }
    const auto destination{*directory / "toneferry.db.restore"};
    if (auto restored{data::DatabaseService::restore_backup(source, destination)}; !restored)
    {
        return report("restore", restored.error());
    }
    std::cout << "Verified recovery candidate created at " << destination.string() << '\n';
    std::cout << "The active database was left unchanged\n";
    return EXIT_SUCCESS;
}
