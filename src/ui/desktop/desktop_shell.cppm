export module ToneFerry.UI.Desktop;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;

export namespace tone_ferry::ui::desktop {

/** Qt Widgets shell that borrows the playback ports for its lifetime. Call on the Qt main thread. */
class DesktopShell {
public:
    DesktopShell(core::application::CompositionRoot& root, core::application::PlaybackCommands& commands,
                 core::application::SelectLocalItem selection);
    DesktopShell(const DesktopShell&)            = delete;
    DesktopShell& operator=(const DesktopShell&) = delete;
    ~DesktopShell();

    [[nodiscard]] core::application::Status start(core::audio::PcmFormat format);
    [[nodiscard]] core::application::Status shutdown();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} /* namespace tone_ferry::ui::desktop */
