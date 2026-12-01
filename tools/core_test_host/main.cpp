#include "toneferry/core/domain/build_info.hpp"
#include "toneferry/core/domain/identity.hpp"

#include <cstdlib>
#include <iostream>

int main() {
    using toneferry::core::domain::Uuid;

    // The host is built even when tests are disabled. Exercise every backend entry point.
    const auto roundTrips = [](const Uuid& uuid) { return Uuid::parse(uuid.toString()) == uuid; };
    if (!roundTrips(Uuid::randomV4()) || !roundTrips(Uuid::timeV7())) {
        std::cerr << "UUID backend failed round-trip validation\n";
        return EXIT_FAILURE;
    }

    std::cout << toneferry::core::domain::project_name() << ' '
              << toneferry::core::domain::project_version() << '\n';
    return EXIT_SUCCESS;
}
