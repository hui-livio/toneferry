#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <poll.h>
#include <stdlib.h>
#include <sys/inotify.h>
#include <sys/resource.h>
#include <unistd.h>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Data;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.Arch.InstanceLock;
import ToneFerry.Platform.Arch.LocalFileHost;
import ToneFerry.Platform.Arch.LocalLyrics;
import ToneFerry.Platform.Arch.LocalLyricsCache;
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

    /* en: RAL-META-02 watches the actual sibling before authorization. The explicit selection
       below is the positive control for the same watch.
       zh_CN: RAL-META-02 在授权前监测同名旁文件，随后显式同选作为同一监测点的阳性对照。 */
    struct Watch
    {
        int fd_{::inotify_init1(IN_CLOEXEC | IN_NONBLOCK)};

        Watch()                        = default;
        Watch(const Watch&)            = delete;
        Watch& operator=(const Watch&) = delete;

        ~Watch()
        {
            if (fd_ >= 0)
                ::close(fd_);
        }
    };

    const Watch watch;
    REQUIRE(watch.fd_ >= 0);
    REQUIRE(::inotify_add_watch(watch.fd_, sibling.c_str(), IN_OPEN | IN_ACCESS) >= 0);
    pollfd events{watch.fd_, POLLIN, 0};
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
        REQUIRE(::poll(&events, 1, 0) == 0);
    }
    auto grant{host->authorize({audio, "Song", sibling}, context)};
    REQUIRE(grant);
    const auto chosen{arch::load_local_lyrics(*host, grant->assetRef_, context)};
    REQUIRE(chosen);
    CHECK(chosen->lines().front().text_ == "unselected");
    REQUIRE(::poll(&events, 1, 0) == 1);
    CHECK((events.revents & POLLIN) != 0);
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
    SECTION("selected LRC replaced after authorization")
    {
        sidecar  = files.make_text("Song.lrc", "[00:01]original");
        expected = domain::ErrorCode::IntegrityFailure;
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
    if (expected == domain::ErrorCode::IntegrityFailure)
    {
        fs::rename(*sidecar, files.root() / "Old.lrc");
        files.make_text("Song.lrc", "[00:02]replacement");
    }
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

TEST_CASE("import metadata rechecks authorization and cancellation before delivery", "[local-lyrics][local-metadata]")
{
    LyricsFiles files;
    const auto  music{files.make_audio("TITLE=Provided")};
    const auto  directory{files.root() / "data"};
    const auto  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    auto db{data::DatabaseService::open(directory)};
    REQUIRE(db);
    auto       host{durable_host(**db)};
    auto       context{operation()};
    const auto grant{host->authorize({music, "Song"}, context)};
    REQUIRE(grant);
    bool       invoked{};
    const auto stale{host->inspect_metadata(grant->assetRef_, operation(), [&](auto&) { invoked = true; })};
    REQUIRE_FALSE(stale);
    CHECK(stale.error().code_ == domain::ErrorCode::Forbidden);
    CHECK_FALSE(invoked);
    SECTION("revoked by another host")
    {
        auto       revoker{durable_host(**db)};
        const auto result{host->inspect_metadata(
            grant->assetRef_, context, [&](auto&) { REQUIRE(revoker->revoke_asset(grant->asset_, operation())); })};
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::Forbidden);
    }
    SECTION("cancelled while reading")
    {
        const auto result{
            host->inspect_metadata(grant->assetRef_, context, [&](auto&) { context.cancellation_.cancel(); })};
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::Cancelled);
    }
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
    auto result{
        host->read_lyrics(grant->assetRef_, operation(), [&](auto, auto&, const auto&) -> domain::Result<std::string> {
            invoked = true;
            return "must not read";
        })};
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::Forbidden);
    CHECK_FALSE(invoked);

    SECTION("cancellation before delivery")
    {
        result =
            host->read_lyrics(grant->assetRef_, context, [&](auto, auto&, const auto&) -> domain::Result<std::string> {
                context.cancellation_.cancel();
                return "late lyrics";
            });
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::Cancelled);
    }
    SECTION("deadline before delivery")
    {
        result =
            host->read_lyrics(grant->assetRef_, context, [&](auto, auto&, const auto&) -> domain::Result<std::string> {
                context.deadline_ = domain::SteadyTimePoint::clock::now();
                return "late lyrics";
            });
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::DeadlineExceeded);
    }
    SECTION("in-place sidecar edit after opening the input")
    {
        result = host->read_lyrics(grant->assetRef_, context,
                                   [&](auto, audio::IByteStream& input, const auto&) -> domain::Result<std::string> {
                                       files.make_text("Song.lrc", "a different size and text");
                                       std::array<std::byte, 32> buffer{};
                                       return input.read(buffer).transform(
                                           [](const auto&) { return std::string{"must not be delivered"}; });
                                   });
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::IntegrityFailure);
    }
    SECTION("revocation through a different host")
    {
        auto revoker{durable_host(**db)};
        result =
            host->read_lyrics(grant->assetRef_, context, [&](auto, auto&, const auto&) -> domain::Result<std::string> {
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

using LyricsKey  = plugin::LocalMediaHost::LyricsCacheKey;
using LyricsKind = plugin::LocalMediaHost::LyricsInputKind;

LyricsKey cache_key(plugin::LocalMediaHost& host, const plugin::AssetRef& ref, const domain::OperationContext& context)
{
    std::optional<LyricsKey> found;
    REQUIRE(host.read_lyrics(ref, context, [&](auto, auto&, const auto& key) -> domain::Result<std::string> {
        found = key;
        return "key probe";
    }));
    REQUIRE(found);
    return std::move(*found);
}

TEST_CASE("local lyrics cache reuses only the matching authorized file revision",
          "[lyrics][local-lyrics][lyrics-cache]")
{
    LyricsFiles files;
    auto        host{arch::make_local_file_host()};
    const auto  context{operation()};
    const auto  music{files.make_audio("LYRICS=[00:01]embedded")};
    const auto  sidecar{files.make_text("Song.lrc", "[00:01]original")};
    const auto  grant{host->authorize({music, "Song", sidecar}, context)};
    REQUIRE(grant);
    arch::LocalLyricsCache cache;
    const auto             key{cache_key(*host, grant->assetRef_, context)};
    CHECK(key.asset_ == grant->asset_);
    CHECK(key.provider_ == *context.provider_);
    CHECK(key.kind_ == LyricsKind::Sidecar);
    CHECK_FALSE(cache.find(key));

    const auto first{arch::load_local_lyrics(*host, grant->assetRef_, context, &cache)};
    REQUIRE(first);
    CHECK(cache.find(key) == "[00:01]original");
    /* en: Seed distinguishable valid text under the verified key to prove the read is served by the cache.
       zh_CN: 在已验权键下放入可区分的合法文本，证明读取确实命中缓存。 */
    cache.remember(key, "[00:02]cached value");
    const auto cached{arch::load_local_lyrics(*host, grant->assetRef_, context, &cache)};
    REQUIRE(cached);
    CHECK(cached->lines().front().text_ == "cached value");

    SECTION("same-sized edit with restored modification time does not hit")
    {
        const auto time{fs::last_write_time(sidecar)};
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
        files.make_text("Song.lrc", "[00:01]modified");
        fs::last_write_time(sidecar, time);
        CHECK(cache_key(*host, grant->assetRef_, context) != key);
        const auto refreshed{arch::load_local_lyrics(*host, grant->assetRef_, context, &cache)};
        REQUIRE(refreshed);
        CHECK(refreshed->lines().front().text_ == "modified");
    }
    SECTION("revocation denies old cached text")
    {
        REQUIRE(host->revoke(grant->assetRef_, context));
        const auto revoked{arch::load_local_lyrics(*host, grant->assetRef_, context, &cache)};
        REQUIRE_FALSE(revoked);
        CHECK(revoked.error().code_ == domain::ErrorCode::NotFound);
        const auto reissued{host->reissue_asset_ref(grant->asset_, operation())};
        REQUIRE_FALSE(reissued);
        CHECK(reissued.error().code_ == domain::ErrorCode::Forbidden);
    }
    SECTION("sidecar replacement during cache lookup suppresses a successful result")
    {
        const auto replaced{host->read_lyrics(grant->assetRef_, context,
                                              [&](auto, auto&, const auto& activeKey) -> domain::Result<std::string> {
                                                  REQUIRE(activeKey == key);
                                                  auto hit{cache.find(*activeKey)};
                                                  REQUIRE(hit);
                                                  fs::rename(sidecar, files.root() / "Previous.lrc");
                                                  files.make_text("Song.lrc", "[00:01]new file");
                                                  return std::move(*hit);
                                              })};
        REQUIRE_FALSE(replaced);
        CHECK(replaced.error().code_ == domain::ErrorCode::IntegrityFailure);
        const auto denied{arch::load_local_lyrics(*host, grant->assetRef_, context, &cache)};
        REQUIRE_FALSE(denied);
        CHECK(denied.error().code_ == domain::ErrorCode::IntegrityFailure);
    }
    SECTION("malformed cached text is refreshed from the authorized source")
    {
        cache.remember(key, "[00:90]malformed");
        const auto refreshed{arch::load_local_lyrics(*host, grant->assetRef_, context, &cache)};
        REQUIRE(refreshed);
        CHECK(refreshed->lines().front().text_ == "original");
        CHECK(cache.find(key) == "[00:01]original");
    }
}

TEST_CASE("local lyrics cache bounds anonymous files by bytes and recency", "[lyrics][lyrics-cache]")
{
    const auto owner{domain::ProviderId{"toneferry.local-file"}};
    const auto asset{domain::LocalAssetId{domain::Uuid::random_v4()}};
    const auto key{
        [&](unsigned number) { return LyricsKey{owner, asset, LyricsKind::Embedded, std::to_string(number)}; }};
    arch::LocalLyricsCache cache;
    for (unsigned index{}; index < 32; ++index)
        cache.remember(key(index), "small");
    REQUIRE(cache.find(key(0)) == "small");
    cache.remember(key(32), "new");
    CHECK_FALSE(cache.find(key(1)));
    CHECK(cache.find(key(0)) == "small");

    cache.clear();
    CHECK_FALSE(cache.find(key(0)));
    const std::string large(app::kMaxLyricsTextBytes, 'L');
    for (unsigned index{}; index < 9; ++index)
        cache.remember(key(index), large);
    CHECK_FALSE(cache.find(key(0)));
    REQUIRE(cache.find(key(1)) == large);
    REQUIRE(cache.find(key(8)) == large);
    cache.remember(key(20), large + 'x');
    CHECK_FALSE(cache.find(key(20)));
    auto other{key(8)};
    other.provider_ = domain::ProviderId{"different"};
    CHECK_FALSE(cache.find(other));
    other       = key(8);
    other.kind_ = LyricsKind::Sidecar;
    CHECK_FALSE(cache.find(other));
}

TEST_CASE("local lyrics cache treats anonymous file creation failure as a miss", "[lyrics][lyrics-cache]")
{
    arch::LocalLyricsCache cache;
    const LyricsKey key{domain::ProviderId{"toneferry.local-file"}, domain::LocalAssetId{domain::Uuid::random_v4()},
                        LyricsKind::Sidecar, "original"};
    auto            missing{key};
    missing.revision_ = "different";
    cache.remember(key, "plain text");
    REQUIRE(cache.find(key) == "plain text");
    struct rlimit previous{};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &previous) == 0);
    auto lowered{previous};
    lowered.rlim_cur = 0;
    const auto loweredStatus{::setrlimit(RLIMIT_NOFILE, &lowered)};
    if (loweredStatus == 0)
        cache.remember(missing, "new");
    const auto restoredStatus{::setrlimit(RLIMIT_NOFILE, &previous)};
    REQUIRE(loweredStatus == 0);
    REQUIRE(restoredStatus == 0);
    CHECK_FALSE(cache.find(missing));
    CHECK(cache.find(key) == "plain text");
}

TEST_CASE("RAL-LOCAL-01 stale selections cannot deliver audio or cached lyrics", "[.][ral-local-01]")
{
    const auto* root{std::getenv("TONEFERRY_RAL_DATASET")};
    REQUIRE(root);
    REQUIRE(*root);
    const auto  base{fs::path{root} / "audio/flac"};
    LyricsFiles files;
    const auto  music{files.root() / "Song.flac"};
    const auto  sidecar{files.root() / "Song.lrc"};
    const auto  copy = [&](const fs::path& audioPath, const fs::path& lyricsPath) {
        REQUIRE(fs::copy_file(base / "star-spangled-banner.flac", audioPath));
        REQUIRE(fs::copy_file(base / "star-spangled-banner.lrc", lyricsPath));
    };
    copy(music, sidecar);
    auto                   host{arch::make_local_file_host()};
    arch::LocalLyricsCache cache;
    const auto             playbackContext = [] {
        auto context{operation()};
        context.playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()};
        context.playbackGeneration_ = 1;
        return context;
    };
    auto       context{playbackContext()};
    const auto grant{host->authorize({music, "Song", sidecar}, context)};
    REQUIRE(grant);
    const auto playback{host->create_playback_ref(grant->assetRef_, context)};
    REQUIRE(playback);
    REQUIRE(host->open_stream(*playback, context));
    const auto original{arch::load_local_lyrics(*host, grant->assetRef_, context, &cache)};
    REQUIRE(original);
    REQUIRE_FALSE(original->lines().empty());
    domain::ErrorCode expected{domain::ErrorCode::NotFound};
    std::string_view  key{"local_media.reference_not_found"};
    SECTION("revoked")
    {
        REQUIRE(host->revoke(grant->assetRef_, context));
    }
    SECTION("changed provider")
    {
        context.provider_ = domain::ProviderId{"fixture.other"};
        expected          = domain::ErrorCode::Forbidden;
        key               = "local_media.reference_forbidden";
    }
    SECTION("moved or replaced")
    {
        fs::rename(music, files.root() / "old.flac");
        fs::rename(sidecar, files.root() / "old.lrc");
        key = "local_media.file_missing";
        const bool replace{GENERATE(false, true)};
        CAPTURE(replace);
        if (replace)
        {
            REQUIRE(fs::copy_file(base / "samplelib-6s.flac", music));
            files.make_text("Song.lrc", "[00:01]replacement");
            expected = domain::ErrorCode::IntegrityFailure;
            key      = "local_media.file_identity_changed";
        }
    }
    /* en: A warm cache must pass the same authorization checks as a fresh stream. Only stable
       error keys may leave the host, never a local path or lyric text.
       zh_CN: 缓存命中与重新开流都须验权。宿主仅返回稳定错误键，不返回本地路径或歌词正文。 */
    const auto denied = [&](const auto& result) {
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == expected);
        CHECK(result.error().messageKey_ == key);
        CHECK(result.error().safeDetails_.empty());
    };
    denied(host->open_stream(*playback, context));
    denied(arch::load_local_lyrics(*host, grant->assetRef_, context, &cache));
    const auto freshAudio{files.root() / "Fresh.flac"};
    const auto freshLyrics{files.root() / "Fresh.lrc"};
    copy(freshAudio, freshLyrics);
    const auto next{playbackContext()};
    const auto fresh{host->authorize({freshAudio, "Fresh", freshLyrics}, next)};
    REQUIRE(fresh);
    const auto ref{host->create_playback_ref(fresh->assetRef_, next)};
    REQUIRE(ref);
    const auto stream{host->open_stream(*ref, next)};
    REQUIRE(stream);
    CHECK((*stream)->capabilities().size_ == fs::file_size(freshAudio));
    const auto timeline{arch::load_local_lyrics(*host, fresh->assetRef_, next, &cache)};
    REQUIRE(timeline);
    REQUIRE(timeline->lines().size() == original->lines().size());
    CHECK(timeline->lines().front().text_ == original->lines().front().text_);
}

} /* namespace */
