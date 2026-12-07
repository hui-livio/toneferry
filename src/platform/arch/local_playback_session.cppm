export module ToneFerry.Platform.Arch.LocalPlaybackSession;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::platform::arch {

enum class LocalPlaybackState { Idle, Opening, Playing, Finished, Failed };

struct LocalPlaybackSnapshot {
    LocalPlaybackState                     state_{LocalPlaybackState::Idle};
    std::optional<core::domain::ErrorCode> error_{};
};

/** Arch 单文件 Alpha 装配。拥有组合根与 Provider；所有公开调用在组合根拥有者线程。 */
class LocalPlaybackSession {
public:
    LocalPlaybackSession(std::filesystem::path worker, std::vector<std::byte> archive,
                         std::optional<core::plugin::Ed25519PublicKey> key,
                         std::unique_ptr<core::audio::IAudioOutput>    output);
    ~LocalPlaybackSession();
    LocalPlaybackSession(const LocalPlaybackSession&)            = delete;
    LocalPlaybackSession& operator=(const LocalPlaybackSession&) = delete;

    [[nodiscard]] core::application::Status start();
    /** 仅接受用户明确选择的绝对路径或可信随包样例；在途期间拒绝新选择。 */
    [[nodiscard]] core::application::Status open_file(std::filesystem::path path, std::string displayName);
    /** 交付就绪操作，并返回只读状态；Playing 表示已提交首帧，而非硬件听感确认。 */
    [[nodiscard]] LocalPlaybackSnapshot poll();
    [[nodiscard]] core::application::Status shutdown();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} /* namespace tone_ferry::platform::arch */
