export module ToneFerry.Platform.Arch.WslgAudioOutput;

import std;
import ToneFerry.Core.Audio;

export namespace tone_ferry::platform::arch
{
/** en: Returns an owned output for the WSLg Pulse socket only. Use serially on Audio.
 * Reject fixed routes. A disconnect requires closing and reopening the output.
 * Timing estimates media consumption at the server write callback.
 * zh_CN: 返回仅连接 WSLg Pulse 套接字的自有输出，在 Audio 域串行调用。
 * 拒绝固定路由，断开后必须关闭再打开。按服务端请求写入的回调估算媒体消费。 */
[[nodiscard]] std::unique_ptr<core::audio::IAudioOutput> make_wslg_audio_output();
} /* namespace tone_ferry::platform::arch */
