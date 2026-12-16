export module ToneFerry.UI.Desktop.Transport;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.PlaybackViewModel;

import ToneFerry.UI.Desktop.ViewTypes;

export namespace tone_ferry::ui::desktop::view_detail
{
/** en: UI-thread playback bindings. The shell owns all references and callback targets until after disconnecting the pump.
    zh_CN: 界面线程的播放绑定。所有引用与回调目标由窗口持有，直至断开轮询定时器之后。 */
struct Transport
{
    QWidget&                                                      window_;
    platform::arch::LocalPlaybackSession&                         session_;
    PlaybackViewModel<platform::arch::LocalPlaybackSession>&      playback_;
    QTimer&                                                       pump_;
    QSlider&                                                      progress_;
    QPushButton&                                                  open_;
    QPushButton&                                                  playSample_;
    QPushButton&                                                  toggle_;
    QPushButton&                                                  pause_;
    QPushButton&                                                  stop_;
    QLabel&                                                       status_;
    QLabel&                                                       time_;
    QFileDialog&                                                  picker_;
    QPushButton*&                                                 returnFocus_;
    std::optional<bool>&                                          sourceRequest_;
    bool&                                                         retryDisable_;
    const std::filesystem::path&                                  sample_;
    std::function<const platform::arch::LocalPlaybackSnapshot&()> pollSnapshot_;
    std::function<void(bool)>                                     setEnabled_;
    std::function<void()>                                         refreshSettingsSource_;
    std::function<void()>                                         clearTitle_;
    std::function<void()>                                         showPrimary_;
    std::function<void()>                                         parkFocus_;
    std::function<void(std::uint32_t)>                            showRestored_;
    std::function<void(const QString&)>                           showStatus_;
    std::function<void(int)>                                      showTime_;
    std::function<void(bool)>                                     beginRestored_;
    std::function<void(core::application::Status)>                submitQueue_;
    /** en: Wire the controls once, using a context destroyed before this object.
    zh_CN: 一次性连接播放控件，信号上下文必须先于此对象销毁。 */
    void bind(QObject& context);
    /** en: Drain one snapshot and update the shared playback controls.
    zh_CN: 消费一份快照并更新共享播放控件。 */
    void on_tick();
};

} /* namespace tone_ferry::ui::desktop::view_detail */
