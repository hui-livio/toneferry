module ToneFerry.Platform.Arch.LocalLyrics;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.Arch.LocalLyricsCache;
import ToneFerry.Platform.FFmpeg.LocalFlacDecoder;

namespace tone_ferry::platform::arch
{
namespace
{
namespace app    = core::application;
namespace audio  = core::audio;
namespace domain = core::domain;
namespace plugin = core::plugin;

std::unexpected<domain::ServiceError> fail(domain::ErrorCode code, const char* message,
                                           const domain::OperationContext& context)
{
    return std::unexpected(domain::ServiceError{.code_        = code,
                                                .messageKey_  = message,
                                                .provider_    = context.provider_,
                                                .operation_   = context.operationId_,
                                                .safeDetails_ = {}});
}

domain::Result<std::string> read_sidecar(audio::IByteStream& stream, const domain::OperationContext& context)
{
    const auto caps{stream.capabilities()};
    if (!caps.readable_ || !caps.finite_ || !caps.size_)
        return fail(domain::ErrorCode::InvalidArgument, "lyrics.invalid_sidecar_stream", context);
    if (*caps.size_ > app::kMaxLyricsTextBytes)
        return fail(domain::ErrorCode::InvalidArgument, "lyrics.limit", context);
    std::string text(static_cast<std::size_t>(*caps.size_), '\0');
    auto        remaining{std::as_writable_bytes(std::span{text})};
    while (!remaining.empty())
    {
        if (auto active{context.check_active(domain::SteadyTimePoint::clock::now())}; !active)
            return std::unexpected(std::move(active.error()));
        const auto read{stream.read(remaining.first(std::min<std::size_t>(remaining.size(), 4096)))};
        if (!read)
            return std::unexpected(read.error());
        if (read->status_ == audio::ReadStatus::WouldBlock)
            return fail(domain::ErrorCode::Busy, "lyrics.stream_would_block", context);
        if (read->status_ == audio::ReadStatus::EndOfStream)
            return fail(domain::ErrorCode::IntegrityFailure, "lyrics.stream_truncated", context);
        remaining = remaining.subspan(read->bytes_);
    }
    return text;
}
} /* namespace */

domain::Result<app::LyricsTimeline> load_local_lyrics(plugin::LocalMediaHost& host, const plugin::AssetRef& asset,
                                                      const domain::OperationContext& context, LocalLyricsCache* cache)
{
    using Host = plugin::LocalMediaHost;
    std::optional<app::LyricsTimeline>  timeline;
    std::optional<Host::LyricsCacheKey> insertKey;
    const auto reader{[&](Host::LyricsInputKind kind, audio::IByteStream& input,
                          const std::optional<Host::LyricsCacheKey>& key) -> domain::Result<std::string> {
        if (cache && key)
        {
            if (auto hit{cache->find(*key)}; hit)
            {
                if (auto parsed{app::LyricsTimeline::parse(*hit)}; parsed)
                {
                    timeline.emplace(std::move(*parsed));
                    return std::move(*hit);
                }
            }
        }
        auto raw{kind == Host::LyricsInputKind::Sidecar
                     ? read_sidecar(input, context)
                     : ffmpeg::read_local_flac_lyrics(input, context, app::kMaxLyricsTextBytes)};
        if (!raw)
            return raw;
        auto parsed{app::LyricsTimeline::parse(*raw)};
        if (!parsed)
            return std::unexpected(std::move(parsed.error()));
        timeline.emplace(std::move(*parsed));
        if (cache && key)
            insertKey = key;
        return raw;
    }};
    auto       text{host.read_lyrics(asset, context, reader)};
    if (!text)
        return std::unexpected(std::move(text.error()));
    if (auto active{context.check_active(domain::SteadyTimePoint::clock::now())}; !active)
        return std::unexpected(std::move(active.error()));
    /* en: Publish only after the host has revalidated authorization and the input revision following parsing.
       zh_CN: 仅在解析后由宿主再次验证授权与输入版本成功时，才发布缓存。 */
    if (insertKey)
        cache->remember(*insertKey, *text);
    return std::move(*timeline);
}
} /* namespace tone_ferry::platform::arch */
