export module ToneFerry.Platform.Arch.PipeWireAudioOutput;

import std;
import ToneFerry.Core.Audio;

export namespace tone_ferry::platform::arch
{

/** en: On a worker thread, take an owned snapshot of node.name IDs and the policy default using
 * a private loop. Cancellation wakes registry waits. Observed cancellation, discovery failure or
 * the two-second sync timeout yields an empty list. No playback stream is opened.
 * zh_CN: 在工作线程用独立循环获取自有的 node.name 标识与策略默认值快照。取消会唤醒注册表等待。
 * 观察到取消、发现失败或同步超时（两秒）时返回空列表。不会打开播放流。
 */
[[nodiscard]] core::audio::DeviceList discover_pipewire_devices(std::stop_token stop);

/** en: Returns an owned adapter for serial use on Audio. Snapshots use node.name IDs and the policy
 * default, or empty results on discovery failure. Fixed requires a nonempty ID without embedded NUL.
 * Negotiation (two seconds), missing or disconnected targets report AudioDeviceUnavailable. After
 * losing a fixed target, close and explicitly reopen. Timing estimates consumption at the callback.
 * zh_CN: 返回由调用方持有、在 Audio 域串行使用的适配器。快照采用 node.name 标识和策略默认值，
 * 发现失败返回空。固定标识须非空且不含 NUL。协商超时（两秒）、目标缺失或断开均报告
 * AudioDeviceUnavailable。固定目标丢失后须关闭并显式重开。按回调取帧估算消费。
 */
[[nodiscard]] std::unique_ptr<core::audio::IAudioOutput> make_pipewire_audio_output();

} /* namespace tone_ferry::platform::arch */
