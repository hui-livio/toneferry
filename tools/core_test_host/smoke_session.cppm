export module ToneFerry.Tools.SmokeSession;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;

export namespace tone_ferry::tools
{

inline constexpr core::audio::PcmFormat kProbeFormat{.sampleRate_ = 48000,
                                                     .layout_     = core::audio::ChannelLayout::Mono,
                                                     .sampleType_ = core::audio::SampleType::Signed16};

/** Owns the in-memory playback assembly shared by the two development hosts. */
class SmokeSession
{
public:
    SmokeSession();
    SmokeSession(const SmokeSession&)            = delete;
    SmokeSession& operator=(const SmokeSession&) = delete;
    ~SmokeSession();

    [[nodiscard]] core::application::CompositionRoot& root() noexcept;
    [[nodiscard]] core::application::PlaybackCommands& commands() noexcept;
    [[nodiscard]] core::application::SelectLocalItem selection() const noexcept;
    /** Read after shutdown, which drains the Database worker. */
    [[nodiscard]] bool has_saved_selection() const noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} /* namespace tone_ferry::tools */
