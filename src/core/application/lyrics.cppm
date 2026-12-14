export module ToneFerry.Core.Application:Lyrics;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::application
{
/** en: Maximum UTF-8 text bytes before parsing or after repeated timestamps expand the lines.
 * zh_CN: 解析前以及重复时间戳展开后允许的最大 UTF-8 文本字节数。 */
inline constexpr std::size_t kMaxLyricsTextBytes{256 * 1024};

/** en: Only timed lyrics participate in playback highlighting.
 * zh_CN: 只有带时间戳的歌词参与播放高亮。 */
enum class LyricsKind : std::uint8_t
{
    Synced,
    Unsynced,
};

/** en: Owned text and its authored timestamp in milliseconds, absent for plain text.
 * zh_CN: 自有歌词文本和原始毫秒时间戳；纯文本没有时间戳。 */
struct LyricsLine
{
    std::optional<std::uint32_t> timeMs_;
    std::string                  text_;
};

/** en: An owning, read-only timeline independent of the file, player and database. Concurrent const reads are safe.
 * zh_CN: 持有数据的只读时间轴，不依赖文件、播放器或数据库。允许并发只读。 */
class LyricsTimeline
{
public:
    /** en: Parse borrowed UTF-8 text (optional BOM, LF/CRLF). Supports [mm:ss] and 1–3 decimal digits,
     * multiple timestamps per line, and one signed LRC offset. Timed documents retain only timed lines;
     * plain documents preserve nonblank lines in source order. Raw and expanded text are each limited to
     * 256 KiB, with up to 8192 output lines. Returns NotFound for no content, InvalidArgument for bad input.
     * zh_CN: 解析借用的 UTF-8 文本（可带 BOM，支持 LF/CRLF）。支持 [mm:ss]、1～3 位小数、单行多个
     * 时间戳及一个有符号 LRC 偏移。同步歌词只保留定时行，纯文本按原顺序保留非空行。原始与展开文本
     * 分别最多 256 KiB，输出最多 8192 行。无内容返回 NotFound，输入无效返回 InvalidArgument。 */
    [[nodiscard]] static domain::Result<LyricsTimeline> parse(std::string_view text);

    /** en: Timed or plain text, inferred from the parsed lines.
     * zh_CN: 从已解析歌词行判断同步或纯文本类型。 */
    [[nodiscard]] LyricsKind kind() const noexcept;

    /** en: Borrow lines until this timeline is moved, assigned or destroyed. Timed lines are sorted;
     * equal timestamps keep their original order.
     * zh_CN: 借用歌词行，时间轴被移动、赋值或销毁时失效。定时行已排序，同一时间戳保持原顺序。 */
    [[nodiscard]] std::span<const LyricsLine> lines() const& noexcept;
    [[nodiscard]] std::span<const LyricsLine> lines() const&& = delete;

    /** en: Use the committed playback position and the saved per-track offset. Both a positive LRC offset
     * and a positive user offset advance highlighting. Return the last eligible index, or no index for
     * plain text or a position before the first line. Does not change playback or hold a clock.
     * zh_CN: 使用已提交的播放位置与曲目偏移。正的 LRC 偏移或用户偏移均提前高亮。返回最后一个已到达的
     * 歌词行下标；纯文本及早于首行时无下标。不改变播放，也不持有时钟。 */
    [[nodiscard]] std::optional<std::size_t> current_line(std::uint32_t positionMs,
                                                          std::int32_t  userOffsetMs) const noexcept;

private:
    LyricsTimeline() = default;

    std::vector<LyricsLine> lines_;
    std::int32_t            sourceOffsetMs_{};
};
} /* namespace tone_ferry::core::application */
