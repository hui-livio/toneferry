module ToneFerry.Core.Application;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::application
{
namespace
{
constexpr std::size_t kMaxTextBytes{256 * 1024};
constexpr std::size_t kMaxLines{8192};

std::unexpected<domain::ServiceError> failure(domain::ErrorCode code, const char* key)
{
    return std::unexpected{
        domain::ServiceError{.code_ = code, .messageKey_ = key, .safeDetails_ = {}}
    };
}

bool valid_utf8(std::string_view input)
{
    while (!input.empty())
    {
        const auto lead{static_cast<unsigned char>(input.front())};
        input.remove_prefix(1);
        if (lead < 0x80)
        {
            if (lead == 0)
                return false;
            continue;
        }
        if (lead < 0xc2 || lead > 0xf4)
            return false;
        const std::size_t count{lead < 0xe0 ? 1U : lead < 0xf0 ? 2U : 3U};
        if (input.size() < count)
            return false;
        const auto second{static_cast<unsigned char>(input.front())};
        /* en: Reject overlong encodings, surrogates and values above U+10FFFF, not just bad continuation bytes.
           zh_CN: 除无效续字节外，也拒绝过长编码、代理码点及大于 U+10FFFF 的值。 */
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second > 0x9f) || (lead == 0xf0 && second < 0x90) ||
            (lead == 0xf4 && second > 0x8f) || !std::ranges::all_of(input.substr(0, count), [](unsigned char byte) {
                return byte >= 0x80 && byte <= 0xbf;
            }))
            return false;
        input.remove_prefix(count);
    }
    return true;
}

template <std::integral Integer> bool read_decimal(std::string_view text, Integer& number)
{
    if (text.empty())
        return false;
    const auto* end{text.data() + text.size()};
    const auto  parsed{std::from_chars(text.data(), end, number)};
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

std::optional<std::uint32_t> read_timestamp(std::string_view tag)
{
    const auto colon{tag.find(':')};
    if (colon == std::string_view::npos)
        return std::nullopt;
    const auto    secondsText{tag.substr(colon + 1)};
    const auto    dot{secondsText.find('.')};
    std::uint32_t minutes{}, seconds{}, fraction{};
    const auto    wholeSeconds{secondsText.substr(0, dot)};
    if (!read_decimal(tag.substr(0, colon), minutes) || wholeSeconds.size() != 2 ||
        !read_decimal(wholeSeconds, seconds) || seconds >= 60)
        return std::nullopt;
    if (dot != std::string_view::npos)
    {
        const auto digits{secondsText.substr(dot + 1)};
        if (digits.size() > 3 || !read_decimal(digits, fraction))
            return std::nullopt;
        fraction *= digits.size() == 1 ? 100U : digits.size() == 2 ? 10U : 1U;
    }
    const auto milliseconds{std::uint64_t{minutes} * 60'000 + seconds * 1000 + fraction};
    if (!std::in_range<std::uint32_t>(milliseconds))
        return std::nullopt;
    return static_cast<std::uint32_t>(milliseconds);
}

bool timestamp_candidate(std::string_view tag)
{
    return !tag.empty() && tag.front() >= '0' && tag.front() <= '9' && tag.contains(':');
}

bool is_metadata(std::string_view tag)
{
    constexpr std::array<std::string_view, 8> kFields{"al", "ar", "au", "by", "length", "re", "ti", "ve"};
    const auto                                colon{tag.find(':')};
    return colon != std::string_view::npos && std::ranges::contains(kFields, tag.substr(0, colon));
}

bool fits(std::size_t alreadyUsed, std::size_t times, std::size_t bytesPerLine)
{
    return bytesPerLine == 0 || times <= (kMaxTextBytes - alreadyUsed) / bytesPerLine;
}
} /* namespace */

domain::Result<LyricsTimeline> LyricsTimeline::parse(std::string_view input)
{
    if (input.size() > kMaxTextBytes)
        return failure(domain::ErrorCode::InvalidArgument, "lyrics.limit");
    if (!valid_utf8(input))
        return failure(domain::ErrorCode::InvalidArgument, "lyrics.encoding");
    if (input.starts_with("\xef\xbb\xbf"))
        input.remove_prefix(3);

    LyricsTimeline             timeline;
    std::vector<LyricsLine>    plain;
    std::vector<std::uint32_t> stamps;
    std::size_t                syncedBytes{};
    bool                       offsetSeen{};
    bool                       plainLimitExceeded{};
    while (!input.empty())
    {
        const auto end{input.find('\n')};
        auto       line{input.substr(0, end)};
        input.remove_prefix(end == std::string_view::npos ? input.size() : end + 1);
        if (line.ends_with('\r'))
            line.remove_suffix(1);
        if (line.find_first_not_of(" \t") == std::string_view::npos)
            continue;

        if (line.starts_with('[') && line.find(']') == line.size() - 1)
        {
            const auto tag{line.substr(1, line.size() - 2)};
            if (tag.starts_with("offset:"))
            {
                auto value{tag.substr(7)};
                if (value.starts_with('+'))
                {
                    value.remove_prefix(1);
                    if (value.starts_with('-'))
                        return failure(domain::ErrorCode::InvalidArgument, "lyrics.offsetTag");
                }
                if (offsetSeen || !read_decimal(value, timeline.sourceOffsetMs_))
                    return failure(domain::ErrorCode::InvalidArgument, "lyrics.offsetTag");
                offsetSeen = true;
                continue;
            }
            if (is_metadata(tag))
                continue;
        }

        stamps.clear();
        while (line.starts_with('['))
        {
            const auto close{line.find(']')};
            const auto tag{line.substr(1, close == std::string_view::npos ? close : close - 1)};
            if (!timestamp_candidate(tag))
                break;
            const auto stamp{close == std::string_view::npos ? std::nullopt : read_timestamp(tag)};
            if (!stamp)
                return failure(domain::ErrorCode::InvalidArgument, "lyrics.timestamp");
            if (stamps.size() == kMaxLines - timeline.lines_.size())
                return failure(domain::ErrorCode::InvalidArgument, "lyrics.limit");
            stamps.push_back(*stamp);
            line.remove_prefix(close + 1);
        }
        if (stamps.empty())
        {
            if (timeline.lines_.empty() && plain.size() < kMaxLines)
                plain.emplace_back(std::nullopt, std::string{line});
            else if (timeline.lines_.empty())
                plainLimitExceeded = true;
            continue;
        }

        /* en: Timestamp repetition can expand a short input significantly. Charge each copy before allocating it.
           zh_CN: 重复时间戳可能大幅扩张较短的输入，在分配前按每份副本计入限额。 */
        if (!fits(syncedBytes, stamps.size(), line.size()))
            return failure(domain::ErrorCode::InvalidArgument, "lyrics.limit");
        syncedBytes += stamps.size() * line.size();
        for (const auto stamp : stamps)
            timeline.lines_.emplace_back(stamp, std::string{line});
    }

    if (timeline.lines_.empty())
    {
        if (plainLimitExceeded)
            return failure(domain::ErrorCode::InvalidArgument, "lyrics.limit");
        if (plain.empty())
            return failure(domain::ErrorCode::NotFound, "lyrics.empty");
        timeline.lines_ = std::move(plain);
    }
    else
    {
        std::ranges::stable_sort(timeline.lines_, {}, &LyricsLine::timeMs_);
    }
    return timeline;
}

LyricsKind LyricsTimeline::kind() const noexcept
{
    return !lines_.empty() && lines_.front().timeMs_ ? LyricsKind::Synced : LyricsKind::Unsynced;
}

std::span<const LyricsLine> LyricsTimeline::lines() const& noexcept
{
    return lines_;
}

std::optional<std::size_t> LyricsTimeline::current_line(std::uint32_t positionMs,
                                                        std::int32_t  userOffsetMs) const noexcept
{
    if (kind() != LyricsKind::Synced)
        return std::nullopt;
    /* en: Keep the comparison signed even near time zero and at the largest representable playback position.
       zh_CN: 比较使用有符号数，兼顾接近零点和达到最大可表示播放位置的情况。 */
    const auto effectiveTime{std::int64_t{positionMs} + userOffsetMs + sourceOffsetMs_};
    const auto next{std::ranges::upper_bound(lines_, effectiveTime, {},
                                             [](const LyricsLine& line) { return std::int64_t{*line.timeMs_}; })};
    if (next == lines_.begin())
        return std::nullopt;
    return static_cast<std::size_t>(next - lines_.begin() - 1);
}
} /* namespace tone_ferry::core::application */
