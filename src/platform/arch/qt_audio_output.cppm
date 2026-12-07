export module ToneFerry.Platform.Arch.QtAudioOutput;

import std;
import ToneFerry.Core.Audio;

export namespace tone_ferry::platform::arch
{

/** en: Creates the Qt default output. The host runs a QCoreApplication event loop; call serially on Audio. The adapter thread owns the device and rejects PulseAudio on Linux.
 * zh_CN: 创建 Qt 默认输出。宿主须运行 QCoreApplication 事件循环；在 Audio 域串行调用。适配器线程独占设备，Linux 上拒绝 PulseAudio 后端。
 */
[[nodiscard]] std::unique_ptr<core::audio::IAudioOutput> make_qt_audio_output();

} /* namespace tone_ferry::platform::arch */
