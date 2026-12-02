#include "toneferry/core/application/composition_root.hpp"
#include "toneferry/core/domain/build_info.hpp"
#include "toneferry/core/domain/identity.hpp"

#include <cstdlib>
#include <iostream>
#include <memory>
#include <utility>

namespace {

namespace application = toneferry::core::application;
using toneferry::core::domain::SteadyTimePoint;
namespace audio = toneferry::core::audio;

// 无 UI 宿主没有数据库、插件线程或平台句柄，只验证生命周期边界。
// The headless host has no database, plugin thread, or platform handles; it exercises the lifecycle boundary.
class HeadlessServices final : public application::ICompositionServices {
public:
    [[nodiscard]] application::Status openStorage() override { return {}; }
    [[nodiscard]] application::Status startPluginWorker() override { return {}; }
    void notifyClosing() noexcept override {}
    [[nodiscard]] application::Status quiesceWork(SteadyTimePoint /*deadline*/) noexcept override { return {}; }
    [[nodiscard]] application::Status savePlaybackState(const audio::IAudioOutput& output,
                                                        SteadyTimePoint /*deadline*/) override {
        auto timing = output.queryTiming();
        if (!timing) {
            return std::unexpected(std::move(timing.error()));
        }
        return {};
    }
    [[nodiscard]] application::Status checkpointStorage(SteadyTimePoint /*deadline*/) override { return {}; }
    void closeStorage() noexcept override {}
    void releasePlatform() noexcept override {}
};

}  // namespace

int main() {
    using toneferry::core::domain::Uuid;

    // 即使关闭测试也链接并调用所有 UUID 后端接口，让缺失实现尽早暴露。
    // Exercise every UUID backend entry point, even when tests are disabled, to catch missing symbols.
    const auto roundTrips = [](const Uuid& uuid) { return Uuid::parse(uuid.toString()) == uuid; };
    if (!roundTrips(Uuid::randomV4()) || !roundTrips(Uuid::timeV7())) {
        std::cerr << "UUID backend failed round-trip validation\n";
        return EXIT_FAILURE;
    }

    application::CompositionRoot root{std::make_unique<HeadlessServices>(), audio::makeNullAudioOutput()};
    constexpr std::uint32_t      sampleRate = 48000;
    if (const auto startup = root.start(audio::PcmFormat{.sampleRate = sampleRate}); !startup) {
        std::cerr << "Headless startup failed: " << startup.error().messageKey << '\n';
        return EXIT_FAILURE;
    }
    if (const auto command = root.dispatch([] { return application::Status{}; }); !command) {
        std::cerr << "Headless command failed: " << command.error().messageKey << '\n';
        return EXIT_FAILURE;
    }
    if (const auto shutdown = root.shutdown(); !shutdown) {
        std::cerr << "Headless shutdown failed: " << shutdown.error().messageKey << '\n';
        return EXIT_FAILURE;
    }

    std::cout << toneferry::core::domain::project_name() << ' ' << toneferry::core::domain::project_version() << '\n';
    return EXIT_SUCCESS;
}
