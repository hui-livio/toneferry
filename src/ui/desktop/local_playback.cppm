export module ToneFerry.UI.Desktop.LocalPlayback;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

export namespace tone_ferry::ui::desktop {

/** 单文件 Alpha 窗口。仅在 Qt 应用线程使用；会话和样例文件须存活到关停完成。 */
class LocalPlayback {
public:
    LocalPlayback(platform::arch::LocalPlaybackSession& session, std::filesystem::path sample);
    ~LocalPlayback();
    LocalPlayback(const LocalPlayback&)            = delete;
    LocalPlayback& operator=(const LocalPlayback&) = delete;

    /** 即使启动失败也显示窗口，并禁用不可用的入口。 */
    [[nodiscard]] core::application::Status start();
    [[nodiscard]] core::application::Status shutdown();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} /* namespace tone_ferry::ui::desktop */
