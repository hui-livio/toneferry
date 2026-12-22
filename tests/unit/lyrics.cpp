#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;

namespace
{
using tone_ferry::core::application::LyricsKind;
using tone_ferry::core::application::LyricsTimeline;
using tone_ferry::core::domain::ErrorCode;

TEST_CASE("RAL-META-03 C changes lines exactly at each timestamp", "[.][ral-meta-03]")
{
    const auto* root{std::getenv("TONEFERRY_RAL_DATASET")};
    REQUIRE(root);
    REQUIRE(*root);
    std::ifstream file{std::filesystem::path{root} / "audio/flac/star-spangled-banner.lrc", std::ios::binary};
    REQUIRE(file);
    const std::string text{std::istreambuf_iterator<char>{file}, {}};
    const auto        timeline{LyricsTimeline::parse(text)};
    REQUIRE(timeline);
    constexpr std::array times{1490U, 10740U, 21220U, 30670U, 41780U, 51000U, 60730U, 71710U};
    REQUIRE(timeline->lines().size() == times.size());
    for (std::size_t i{}; i < times.size(); ++i)
    {
        CAPTURE(i);
        const auto at{times[i]};
        CHECK(timeline->lines()[i].timeMs_ == at);
        const auto before{timeline->current_line(at - 1, 0)};
        if (i == 0)
            CHECK_FALSE(before);
        else
            CHECK(before == i - 1);
        CHECK(timeline->current_line(at, 0) == i);
        CHECK(timeline->current_line(at + 1, 0) == i);
    }
    CHECK(timeline->current_line(41280, 500) == 4);
    CHECK(timeline->current_line(41780, -500) == 3);
    CHECK(timeline->current_line(88106, 0) == 7);
}

TEST_CASE("lyrics timeline sorts repeated and equal LRC timestamps", "[lyrics]")
{
    const auto timeline{LyricsTimeline::parse("\xef\xbb\xbf[ti:标题]\r\nintro\r\n[00:05.1][00:01.02]你好\r\n"
                                              "[00:01.020]同一拍\n[00:03]\n[00:04][副歌]")};
    REQUIRE(timeline);
    CHECK(timeline->kind() == LyricsKind::Synced);
    const auto lines{timeline->lines()};
    REQUIRE(lines.size() == 5);
    CHECK(lines[0].timeMs_ == 1020);
    CHECK(lines[0].text_ == "你好");
    CHECK(lines[1].timeMs_ == 1020);
    CHECK(lines[1].text_ == "同一拍");
    CHECK(lines[2].timeMs_ == 3000);
    CHECK(lines[2].text_.empty());
    CHECK(lines[3].text_ == "[副歌]");
    CHECK(lines[4].timeMs_ == 5100);
    CHECK(lines[4].text_ == "你好");
    CHECK_FALSE(timeline->current_line(1019, 0));
    CHECK(timeline->current_line(1020, 0) == 1);
    CHECK(timeline->current_line(9000, 0) == 4);
    CHECK(timeline->current_line(3000, 0) == 2);
}

TEST_CASE("lyrics highlighting combines signed offsets with a committed position", "[lyrics]")
{
    const auto timeline{LyricsTimeline::parse("[00:01]first\n[71582:47.295]last\n[offset:+500]")};
    REQUIRE(timeline);
    CHECK_FALSE(timeline->current_line(0, -1000));
    CHECK_FALSE(timeline->current_line(499, 0));
    CHECK(timeline->current_line(500, 0) == 0);
    CHECK(timeline->current_line(1, 499) == 0);
    CHECK(timeline->current_line(std::numeric_limits<std::uint32_t>::max(), 10'000) == 1);

    const auto delayed{LyricsTimeline::parse("[offset:-500]\n[00:00]first")};
    REQUIRE(delayed);
    CHECK_FALSE(delayed->current_line(499, 0));
    CHECK(delayed->current_line(500, 0) == 0);
}

TEST_CASE("lyrics plain text keeps its order and never highlights", "[lyrics]")
{
    const auto timeline{LyricsTimeline::parse("[ar:Artist]\n第二行\r\n  \n[chorus] 第一行\n[2026]")};
    REQUIRE(timeline);
    CHECK(timeline->kind() == LyricsKind::Unsynced);
    const auto lines{timeline->lines()};
    REQUIRE(lines.size() == 3);
    CHECK(lines[0].text_ == "第二行");
    CHECK(lines[1].text_ == "[chorus] 第一行");
    CHECK(lines[2].text_ == "[2026]");
    CHECK(std::ranges::none_of(lines, [](const auto& line) { return line.timeMs_.has_value(); }));
    CHECK_FALSE(timeline->current_line(1200, 100));
}

TEST_CASE("lyrics reports missing or malformed input without exposing text", "[lyrics]")
{
    SECTION("empty or metadata only")
    {
        const auto input{GENERATE("", " \r\n\t\n", "[ar:X]\n[offset:0]")};
        const auto missing{LyricsTimeline::parse(input)};
        REQUIRE_FALSE(missing);
        CHECK(missing.error().code_ == ErrorCode::NotFound);
    }
    SECTION("invalid UTF-8, offsets, or timestamps")
    {
        const std::string_view input{
            GENERATE(Catch::Generators::as<std::string_view>{}, "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xc0\xaf",
                     "\xe4\xbd", "[offset:1]\n[offset:2]", "[offset:+-1]", "[offset:2147483648]", "[00:60]x", "[00:1]x",
                     "[00:02.]x", "[00:02.0000]x", "[71582:47.296]x", "[00:02 x", std::string_view{"a\0b", 3})};
        const auto invalid{LyricsTimeline::parse(input)};
        REQUIRE_FALSE(invalid);
        CHECK(invalid.error().code_ == ErrorCode::InvalidArgument);
        CHECK(invalid.error().safeDetails_.empty());
    }
}

TEST_CASE("lyrics bounds input, line count and timestamp expansion", "[lyrics]")
{
    std::string input;
    const auto  scenario{GENERATE(0, 1, 2)};
    if (scenario == 0)
        input.assign(256 * 1024 + 1, 'a');
    else if (scenario == 1)
        for (int i{}; i < 8193; ++i)
            input += "a\n";
    else
    {
        for (int i{}; i < 1000; ++i)
            input += "[00:01]";
        input.append(300, 'a');
    }
    const auto rejected{LyricsTimeline::parse(input)};
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().messageKey_ == "lyrics.limit");
}
} /* namespace */
