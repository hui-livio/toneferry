import std;
import toneferry.core.domain;

int main() {
    using toneferry::core::domain::Uuid;
    const auto matches = [](const Uuid& generated, std::string_view marker) {
        return generated.toString() == marker && Uuid::parse(marker) == generated;
    };
    if (!matches(Uuid::randomV4(), "00000000-0000-4000-8000-000000000001")) {
        std::cerr << "Custom v4 marker did not round-trip\n";
        return 1;
    }
    if (!matches(Uuid::timeV7(), "00000000-0000-7000-8000-000000000002")) {
        std::cerr << "Custom v7 marker did not round-trip\n";
        return 1;
    }
    return 0;
}
