export module ToneFerry.UI.Desktop;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;

export namespace tone_ferry::ui::desktop
{

/**
 * @brief Qt Widgets 桌面壳，负责在主线程交付组合根的任务结果。
 * 组合根和播放命令端口由调用方持有，必须比桌面壳活得更久。
 * 所有调用和析构均在 Qt 主线程执行，析构须等正在执行的回调返回。
 */
class DesktopShell
{
public:
    DesktopShell(core::application::CompositionRoot& root, core::application::PlaybackCommands& commands,
                 core::application::SelectLocalItem selection);
    DesktopShell(const DesktopShell&)            = delete;
    DesktopShell& operator=(const DesktopShell&) = delete;
    ~DesktopShell();

    /** 启动一次性组合根。成功后显示窗口，并在 Qt 事件循环中提交冒烟选择。 */
    [[nodiscard]] core::application::Status start(core::audio::PcmFormat format);
    /**
     * @brief 停止接收新命令，交付在途结果并关闭组合根。
     * 从完成回调中直接调用时返回 Busy，并继续交付任务结果，调用方应在回调返回后重试。
     * 窗口关闭事件遇到同样情况时，由桌面壳延后处理。
     */
    [[nodiscard]] core::application::Status shutdown();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} /* namespace tone_ferry::ui::desktop */
