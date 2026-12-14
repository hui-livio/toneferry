export module ToneFerry.Platform.Arch.LocalLyrics;

import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.Arch.LocalLyricsCache;

export namespace tone_ferry::platform::arch
{
/** en: On Plugin, load a bounded, owned timeline using the local asset reference for this operation. A
 * co-selected .lrc takes precedence over the embedded FLAC tag. Missing, revoked or malformed lyrics
 * return an error and do not change playback. A borrowed, optional cache is used only after checking the
 * grant and opened revision. No path or playback grant is required; discard stale results after a source change.
 * zh_CN: 在 Plugin 域用本次操作的本地资产引用读取有界且自有的歌词时间轴。同选的 .lrc 优先于 FLAC 内嵌标签。
 * 歌词缺失、撤销或损坏时返回错误，不改变播放。仅在验权且核对打开的版本后使用可选的借用缓存。
 * 无需路径或播放授权；来源变化后须丢弃旧结果。 */
[[nodiscard]] core::domain::Result<core::application::LyricsTimeline>
load_local_lyrics(core::plugin::LocalMediaHost& host, const core::plugin::AssetRef& asset,
                  const core::domain::OperationContext& context, LocalLyricsCache* cache = nullptr);
} /* namespace tone_ferry::platform::arch */
