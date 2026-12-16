export module ToneFerry.UI.Desktop.Transport;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.PlaybackViewModel;

extern "C++"
{
    class QWidget;
    class QPushButton;
    class QSlider;
    class QLabel;
    class QTimer;
    class QString;
    class QFileDialog;
}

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
    std::function<const platform::arch::LocalPlaybackSnapshot&()> poll_snapshot;
    std::function<void(bool)>                                     set_enabled;
    std::function<void()>                                         refresh_settings_source;
    std::function<void()>                                         clear_title;
    std::function<void()>                                         show_primary;
    std::function<void()>                                         park_focus;
    std::function<void(std::uint32_t)>                            show_restored;
    std::function<void(const QString&)>                           show_status;
    std::function<void(int)>                                      show_time;
    std::function<void(bool)>                                     begin_restored;
    std::function<void(core::application::Status)>                submit_queue;
    /** en: Wire the controls once, using the shell as signal context.
    zh_CN: 以窗口为信号上下文，一次性连接播放控件。 */
    void bind();
    /** en: Drain one snapshot and update the shared playback controls.
    zh_CN: 消费一份快照并更新共享播放控件。 */
    void on_tick();
};

} /* namespace tone_ferry::ui::desktop::view_detail */
