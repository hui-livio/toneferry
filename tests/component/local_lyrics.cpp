#include <catch2/catch_test_macros.hpp>
#include <stdlib.h>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Data;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.Arch.InstanceLock;
import ToneFerry.Platform.Arch.LocalFileHost;
import ToneFerry.Platform.Arch.LocalLyrics;
import ToneFerry.Platform.FFmpeg.LocalFlacDecoder;

namespace
{
namespace app    = tone_ferry::core::application;
namespace arch   = tone_ferry::platform::arch;
namespace audio  = tone_ferry::core::audio;
namespace data   = tone_ferry::core::data;
namespace domain = tone_ferry::core::domain;
namespace fs     = std::filesystem;
namespace plugin = tone_ferry::core::plugin;

class LyricsFiles
{
public:
    LyricsFiles()
    {
        auto        pattern{(fs::temp_directory_path() / "toneferry-lyrics-XXXXXX").string()};
        const auto* directory{::mkdtemp(pattern.data())};
        REQUIRE(directory);
        root_ = directory;
    }

    ~LyricsFiles()
    {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }

    LyricsFiles(const LyricsFiles&)            = delete;
    LyricsFiles& operator=(const LyricsFiles&) = delete;

    fs::path make_text(const fs::path& name, std::string_view text) const
    {
        const auto    path{root_ / name};
        std::ofstream file{path, std::ios::binary};
        REQUIRE(file.write(text.data(), static_cast<std::streamsize>(text.size())));
        file.close();
        REQUIRE(file);
        return path;
    }

    fs::path make_audio(std::string_view comment = {}) const
    {
        std::ifstream     sample{TONE_FERRY_LOCAL_MEDIA_SAMPLE, std::ios::binary};
        const std::string bytes{std::istreambuf_iterator<char>{sample}, {}};
        REQUIRE(bytes.starts_with("fLaC"));
        if (comment.empty())
            return make_text("Song.flac", bytes);
        /* en: Insert a Vorbis-comment block after the mandatory STREAMINFO; keep the original audio frames.
           zh_CN: 在必需的 STREAMINFO 后插入 Vorbis 注释块，保留原有音频帧。 */
        constexpr std::size_t kStreamInfoEnd{4 + 4 + 34};
        REQUIRE(bytes.size() > kStreamInfoEnd);
        REQUIRE(static_cast<unsigned char>(bytes[4]) == 0);
        auto        encode_le{[](std::uint32_t value, std::string& output) {
            for (unsigned shift{}; shift < 32; shift += 8)
                output.push_back(static_cast<char>((value >> shift) & 0xff));
        }};
        std::string block;
        encode_le(0, block);
        encode_le(1, block);
        encode_le(static_cast<std::uint32_t>(comment.size()), block);
        block.append(comment);
        REQUIRE(block.size() <= 0xff'ff'ff);
        auto flac{bytes.substr(0, kStreamInfoEnd)};
        flac.push_back(4);
        for (const auto shift : {16, 8, 0})
            flac.push_back(static_cast<char>((block.size() >> shift) & 0xff));
        flac += block;
        flac.append(bytes.substr(kStreamInfoEnd));
        return make_text("Song.flac", flac);
    }

    fs::path root() const
    {
        return root_;
    }

private:
    fs::path root_;
};

domain::OperationContext operation(std::string owner = "toneferry.local-file")
{
    return {.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
            .deadline_    = domain::SteadyTimePoint::clock::now() + std::chrono::seconds{10},
            .cancellation_{},
            .retryBudget_{},
            .provider_ = domain::ProviderId{std::move(owner)}};
}

std::unique_ptr<plugin::LocalMediaHost> durable_host(data::DatabaseService& db)
{
    return arch::make_local_file_host(arch::LocalAssetStore{
        .stage_ = [&db](auto asset, const auto& owner, const auto& selected,
                        const auto&) { return db.stage_local_asset(asset, owner, selected); },
        .load_ = [&db](auto asset, const auto& owner, const auto&) { return db.load_active_local_asset(asset, owner); },
        .revoked_ = [&db](auto asset, const auto& owner, const auto&) { return db.local_asset_revoked(asset, owner); },
        .change_  = [&db](auto asset, const auto& owner, auto change,
                          const auto&) { return db.change_local_asset(asset, owner, change); }});
}

TEST_CASE("local lyrics reads embedded tags without discovering an unselected sibling", "[lyrics][local-lyrics]")
{
    LyricsFiles files;
    auto        host{arch::make_local_file_host()};
    const auto  context{operation()};
    const auto  sibling{files.make_text("Song.lrc", "[00:01]unselected")};
    const auto  unrelated{files.make_text("Other.lrc", "[00:01]unrelated")};
    const auto  audio{files.make_audio("LYRICS=[00:02]内嵌")};
    for (const auto& selected : {std::optional<fs::path>{}, std::optional{unrelated}})
    {
        const auto grant{host->authorize({audio, "Song", selected}, context)};
        REQUIRE(grant);
        const auto timeline{arch::load_local_lyrics(*host, grant->assetRef_, context)};
        INFO((timeline ? "lyrics found" : timeline.error().messageKey_));
        REQUIRE(timeline);
        REQUIRE(timeline->lines().size() == 1);
        CHECK(timeline->lines().front().text_ == "内嵌");
        CHECK(timeline->current_line(2000, 0) == 0);
    }
    auto grant{host->authorize({audio, "Song", sibling}, context)};
    REQUIRE(grant);
    const auto chosen{arch::load_local_lyrics(*host, grant->assetRef_, context)};
    REQUIRE(chosen);
    CHECK(chosen->lines().front().text_ == "unselected");
}

TEST_CASE("local lyrics retains only the explicitly authorized sibling across reopening", "[lyrics][local-lyrics]")
{
    LyricsFiles files;
    const auto  directory{files.root() / "data"};
    const auto  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto music{files.make_audio()};
    const auto sidecar{files.make_text("Song.lrc", "[00:03]同选")};
    const auto asset{[&] {
        auto db{data::DatabaseService::open(directory)};
        REQUIRE(db);
        auto host{durable_host(**db)};
        auto grant{host->authorize({music, "Song", sidecar}, operation())};
        REQUIRE(grant);
        return grant->asset_;
    }()};
    auto       db{data::DatabaseService::open(directory)};
    REQUIRE(db);
    auto       host{durable_host(**db)};
    const auto context{operation()};
    const auto ref{host->reissue_asset_ref(asset, context)};
    REQUIRE(ref);
    const auto loaded{arch::load_local_lyrics(*host, *ref, context)};
    REQUIRE(loaded);
    CHECK(loaded->lines().front().text_ == "同选");
    auto foreign{context};
    foreign.provider_ = domain::ProviderId{"wrong"};
    const auto denied{arch::load_local_lyrics(*host, *ref, foreign)};
    REQUIRE_FALSE(denied);
    CHECK(denied.error().code_ == domain::ErrorCode::Forbidden);

    fs::rename(sidecar, files.root() / "Previous.lrc");
    files.make_text("Song.lrc", "[00:03]替换");
    const auto replaced{arch::load_local_lyrics(*host, *ref, context)};
    REQUIRE_FALSE(replaced);
    CHECK(replaced.error().code_ == domain::ErrorCode::IntegrityFailure);
    REQUIRE(host->describe(*ref, context));
}

TEST_CASE("local lyrics errors do not prevent decoding authorized playback", "[lyrics][local-lyrics]")
{
    LyricsFiles files;
    auto        host{arch::make_local_file_host()};
    auto        context{operation()};
    context.playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    context.playbackGeneration_ = 1;
    const auto              music{files.make_audio()};
    std::optional<fs::path> sidecar;
    auto                    expected{domain::ErrorCode::InvalidArgument};
    SECTION("missing sidecar and embedded tag")
    {
        files.make_text("Song.lrc", "unselected neighbour");
        expected = domain::ErrorCode::NotFound;
    }
    SECTION("malformed selected LRC")
    {
        sidecar = files.make_text("Song.lrc", "[00:62]bad timestamp");
    }
    SECTION("oversized selected LRC")
    {
        sidecar = files.make_text("Song.lrc", std::string(app::kMaxLyricsTextBytes + 1, 'a'));
    }
    SECTION("a symlink does not grant access")
    {
        const auto other{files.make_text("Other.lrc", "[00:02]not selected")};
        sidecar = files.root() / "Song.lrc";
        fs::create_symlink(other, *sidecar);
        expected = domain::ErrorCode::NotFound;
    }
    const auto grant{host->authorize({music, "Song", sidecar}, context)};
    REQUIRE(grant);
    const auto failed{arch::load_local_lyrics(*host, grant->assetRef_, context)};
    REQUIRE_FALSE(failed);
    CHECK(failed.error().code_ == expected);
    CHECK(failed.error().safeDetails_.empty());
    auto playback{host->create_playback_ref(grant->assetRef_, context)};
    REQUIRE(playback);
    auto stream{host->open_stream(*playback, context)};
    REQUIRE(stream);
    std::size_t frames{};
    REQUIRE(tone_ferry::platform::ffmpeg::decode_local_flac(
        **stream, context.cancellation_,
        [&](audio::PcmFormat, audio::PcmView pcm) -> audio::Status {
            frames += pcm.frameCount_;
            return {};
        },
        context.deadline_));
    CHECK(frames == 79'380);
}

TEST_CASE("local lyrics refuses stale operations and receipts revoked while reading", "[lyrics][local-lyrics]")
{
    LyricsFiles files;
    const auto  music{files.make_audio()};
    const auto  sidecar{files.make_text("Song.lrc", "authorized")};
    const auto  directory{files.root() / "data"};
    const auto  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    auto db{data::DatabaseService::open(directory)};
    REQUIRE(db);
    auto       host{durable_host(**db)};
    auto       context{operation()};
    const auto grant{host->authorize({music, "Song", sidecar}, context)};
    REQUIRE(grant);
    bool invoked{};
    auto result{host->read_lyrics(grant->assetRef_, operation(), [&](auto, auto&) -> domain::Result<std::string> {
        invoked = true;
        return "must not read";
    })};
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::Forbidden);
    CHECK_FALSE(invoked);

    SECTION("cancellation before delivery")
    {
        result = host->read_lyrics(grant->assetRef_, context, [&](auto, auto&) -> domain::Result<std::string> {
            context.cancellation_.cancel();
            return "late lyrics";
        });
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::Cancelled);
    }
    SECTION("deadline before delivery")
    {
        result = host->read_lyrics(grant->assetRef_, context, [&](auto, auto&) -> domain::Result<std::string> {
            context.deadline_ = domain::SteadyTimePoint::clock::now();
            return "late lyrics";
        });
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::DeadlineExceeded);
    }
    SECTION("in-place sidecar edit after opening the input")
    {
        result = host->read_lyrics(
            grant->assetRef_, context, [&](auto, audio::IByteStream& input) -> domain::Result<std::string> {
                files.make_text("Song.lrc", "a different size and text");
                std::array<std::byte, 32> buffer{};
                return input.read(buffer).transform([](const auto&) { return std::string{"must not be delivered"}; });
            });
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::IntegrityFailure);
    }
    SECTION("revocation through a different host")
    {
        auto revoker{durable_host(**db)};
        result = host->read_lyrics(grant->assetRef_, context, [&](auto, auto&) -> domain::Result<std::string> {
            REQUIRE(revoker->revoke_asset(grant->asset_, operation()));
            return "late lyrics";
        });
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::Forbidden);
        const auto reissued{host->reissue_asset_ref(grant->asset_, operation())};
        REQUIRE_FALSE(reissued);
        CHECK(reissued.error().code_ == domain::ErrorCode::Forbidden);
    }
}

TEST_CASE("local lyrics bounds embedded values and supports plain tags", "[lyrics][local-lyrics]")
{
    LyricsFiles files;
    auto        host{arch::make_local_file_host()};
    const auto  context{operation()};
    SECTION("plain unsynced tag")
    {
        const auto grant{host->authorize({files.make_audio("unsyncedlyrics=Plain lyrics"), "Song"}, context)};
        REQUIRE(grant);
        const auto timeline{arch::load_local_lyrics(*host, grant->assetRef_, context)};
        REQUIRE(timeline);
        CHECK(timeline->kind() == app::LyricsKind::Unsynced);
        CHECK(timeline->lines().front().text_ == "Plain lyrics");
    }
    SECTION("embedded input above the lyrics budget")
    {
        const auto path{files.make_audio("LYRICS=" + std::string(app::kMaxLyricsTextBytes + 1, 'a'))};
        const auto grant{host->authorize({path, "Song"}, context)};
        REQUIRE(grant);
        const auto failed{arch::load_local_lyrics(*host, grant->assetRef_, context)};
        REQUIRE_FALSE(failed);
        CHECK(failed.error().code_ == domain::ErrorCode::InvalidArgument);
        CHECK(failed.error().messageKey_ == "lyrics.limit");
    }
}
} /* namespace */
