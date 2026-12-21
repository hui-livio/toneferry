#include <cstdlib>
#include <sodium.h>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.QuickJS;

int main(int argc, char** argv)
{
    namespace domain  = tone_ferry::core::domain;
    namespace runtime = tone_ferry::platform::quickjs;
    tone_ferry::core::plugin::Ed25519PublicKey pin{};
    const bool                                 live{argc == 5 && std::string_view{argv[4]} == "--live"};
    if ((!live && argc != 4) || std::string_view{argv[3]}.size() != 2 * pin.size() ||
        sodium_hex2bin(pin.data(), pin.size(), argv[3], 2 * pin.size(), nullptr, nullptr, nullptr) != 0)
        return EXIT_FAILURE;

    std::ifstream     input{argv[2], std::ios::binary};
    const std::string archive{std::istreambuf_iterator<char>{input}, {}};
    if (archive.empty() || input.bad())
        return EXIT_FAILURE;

    /* en: Each lifecycle operation has its own deadline. Never expose the candidate to playback.
     * zh_CN: 启动和关闭各自限定截止时间，候选会话不接入播放链路。 */
    const auto operation = [] {
        return domain::OperationContext{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                        .deadline_    = std::chrono::steady_clock::now() + std::chrono::seconds{4},
                                        .cancellation_{},
                                        .retryBudget_{}};
    };
    const auto session{
        runtime::LocalProviderSession::start(argv[1], std::as_bytes(std::span{archive}), pin, operation())};
    if (!session)
    {
        std::cerr << session.error().messageKey_ << '\n';
        return EXIT_FAILURE;
    }
    if (live)
    {
        /* en: Require a fresh Worker receipt on the same session before and after candidate failure.
         * zh_CN: 候选失败前后都通过同一会话取得新的 Worker 回执。 */
        const auto probe = [&] {
            auto request{operation()};
            request.provider_ = domain::ProviderId{std::string{tone_ferry::core::plugin::kOfficialLocalPluginId}};
            int        calls{};
            const auto result{(*session)->get_lyrics(request, [&](const auto&) -> domain::Result<void> {
                ++calls;
                return {};
            })};
            return result && calls == 1;
        };
        if (!probe())
            return EXIT_FAILURE;
        std::cout << "ready" << std::endl;
        std::string command;
        if (!std::getline(std::cin, command) || command != "retry" || !probe())
            return EXIT_FAILURE;
    }
    if (const auto stop{(*session)->shutdown(operation())}; !stop)
    {
        std::cerr << stop.error().messageKey_ << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
