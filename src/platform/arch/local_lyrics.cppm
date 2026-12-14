export module ToneFerry.Platform.Arch.LocalLyrics;

import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::platform::arch
{
/** en: On Plugin, load a bounded, owned timeline using the local asset reference for this operation. A
 * co-selected .lrc takes precedence over the embedded FLAC tag. Missing, revoked or malformed lyrics
 * return an error and do not change playback. No path or playback grant is required; callers discard stale
 * results when their current source or request changes.
 * zh_CN: 在 Plugin 域用本次操作的本地资产引用读取有界且自有的歌词时间轴。同选的 .lrc 优先于 FLAC 内嵌标签。
 * 歌词缺失、撤销或损坏时返回错误，不改变播放。无需路径或播放授权；当前来源或请求变化后，调用方须丢弃旧结果。 */
[[nodiscard]] core::domain::Result<core::application::LyricsTimeline>
load_local_lyrics(core::plugin::LocalMediaHost& host, const core::plugin::AssetRef& asset,
                  const core::domain::OperationContext& context);
} /* namespace tone_ferry::platform::arch */
