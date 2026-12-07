export module ToneFerry.Platform.Arch.QtAudioOutput;

import std;
import ToneFerry.Core.Audio;

export namespace tone_ferry::platform::arch {

/**
 * Qt 默认设备输出。宿主须持有 QCoreApplication 并处理应用线程事件。Audio 域串行调用；Qt 设备由适配器的事件线程持有。
 * Linux 上 Qt 的 PulseAudio 后端不支持打开设备。
 */
[[nodiscard]] std::unique_ptr<core::audio::IAudioOutput> make_qt_audio_output();

} /* namespace tone_ferry::platform::arch */
