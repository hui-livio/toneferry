#include <iostream>

#include "toneferry/core/domain/build_info.hpp"

int main() {
    std::cout << toneferry::core::domain::project_name() << ' '
              << toneferry::core::domain::project_version() << '\n';
    return 0;
}
