#include "toneferry/core/domain/build_info.hpp"
#include "toneferry/core/domain/identity.hpp"

#include <cstdlib>
#include <iostream>

int main() {
    using toneferry::core::domain::Uuid;

    // 即使关闭测试也链接并调用所有 UUID 后端接口，让缺失实现尽早暴露。
    // Exercise every UUID backend entry point, even when tests are disabled, to catch missing
    // symbols.
    const auto roundTrips = [](const Uuid& uuid) { return Uuid::parse(uuid.toString()) == uuid; };
    if (!roundTrips(Uuid::randomV4()) || !roundTrips(Uuid::timeV7())) {
        std::cerr << "UUID backend failed round-trip validation\n";
        return EXIT_FAILURE;
    }

    std::cout << toneferry::core::domain::project_name() << ' '
              << toneferry::core::domain::project_version() << '\n';
    return EXIT_SUCCESS;
}
