#include "toneferry/core/domain/build_info.hpp"

#include <iostream>
#include <string_view>

int main(int argc, char* argv[]) {
    using toneferry::core::domain::project_name;
    using toneferry::core::domain::project_version;

    if (argc != 2) {
        std::cerr << "Usage: toneferry_core_smoke_test <expected-version>\n";
        return 1;
    }

    if (project_name() != "ToneFerry") {
        std::cerr << "Unexpected project name: " << project_name() << '\n';
        return 1;
    }

    const std::string_view expected_version{argv[1]};
    if (project_version() != expected_version) {
        std::cerr << "Expected version " << expected_version << ", got " << project_version()
                  << '\n';
        return 1;
    }
    return 0;
}
