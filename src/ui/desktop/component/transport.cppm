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
    bool&                                                         closing_;
    QPushButton&                                                  resumeSaved_;
    QTimer&                                                       pump_;
    QSlider&                                                      progress_;
    QPushButton&                                                  open_;
    QPushButton&                                                  playSample_;
    QPushButton&                                                  toggle_;
    QPushButton&                                                  pause_;
    QPushButton&                                                  stop_;
    QLabel&                                                       status_;
    QLabel&                                                       time_;
    QLabel&                                                       duration_;
    QFileDialog&                                                  picker_;
    QPushButton*&                                                 returnFocus_;
    std::optional<bool>&                                          sourceRequest_;
    bool&                                                         retryDisable_;
    const std::filesystem::path&                                  sample_;
    std::function<const platform::arch::LocalPlaybackSnapshot&()> pollSnapshot_;
    std::function<void(bool)>                                     setEnabled_;
    std::function<void()>                                         refreshSource_;
    std::function<void(const QString&)>                           setTitle_;
    std::function<void()>                                         arrangePlayer_;
    std::function<void()>                                         parkFocus_;
    std::function<void(std::uint32_t)>                            showRestored_;
    std::function<void(const QString&)>                           showStatus_;
    std::function<void(int)>                                      showTime_;
    std::function<void(core::application::Status)>                submitQueue_;
    /** en: Wire the controls once, using a context destroyed before this object.
    zh_CN: 一次性连接播放控件，信号上下文必须先于此对象销毁。 */
    void bind(QObject& context);
    /** en: On the UI thread, render the latest primary action without moving focus.
     * zh_CN: 在 UI 线程根据最近投影显示主操作，保留当前焦点。 */
    void show_primary();

    /** en: On explicit UI activation, resume the checkpoint or play the restored item from the beginning.
     * zh_CN: UI 线程收到用户操作后，从检查点继续或从头播放恢复项。 */
    void begin_restored(bool resumeSaved);

    /** en: On the UI thread, submit one selected group or the bundled sample. The borrowed trigger is
     * a shell-owned button that must outlive this transport. Report admission errors in the shared status.
     * zh_CN: 在 UI 线程提交一组选件或随包样例。借用的触发按钮由窗口持有，须比本绑定长寿。
     * 通过共享状态区报告准入错误。 */
    void begin(const std::filesystem::path& path, const QString& title, QPushButton& trigger,
               std::optional<std::filesystem::path> lyrics = {}, std::vector<std::filesystem::path> following = {});

    /** en: Drain one snapshot and update the shared playback controls.
    zh_CN: 消费一份快照并更新共享播放控件。 */
    void on_tick();
};

} /* namespace tone_ferry::ui::desktop::view_detail */
