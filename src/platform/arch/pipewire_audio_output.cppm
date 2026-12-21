export module ToneFerry.Platform.Arch.PipeWireAudioOutput;

import std;
import ToneFerry.Core.Audio;

export namespace tone_ferry::platform::arch
{

/** en: Owns a private PipeWire loop per open output. Call serially on Audio. Only the default route is
 * supported, with no device inventory. Fixed returns Unsupported. A missing stream or two-second
 * negotiation timeout returns AudioDeviceUnavailable. Timing estimates consumption at the callback.
 * zh_CN: 每个打开的输出独占 PipeWire 循环，在 Audio 域串行调用。仅支持默认路由，不提供设备清单。
 * 固定选路返回 Unsupported，流不可用或协商超时两秒返回 AudioDeviceUnavailable。按回调取帧估算消费。
 */
[[nodiscard]] std::unique_ptr<core::audio::IAudioOutput> make_pipewire_audio_output();

} /* namespace tone_ferry::platform::arch */
