import std;
import ToneFerry.Core.Domain;

int main()
{
    using tone_ferry::core::domain::Uuid;
    if (Uuid::initialize_generation() || !Uuid::initialize_generation())
    {
        std::cerr << "UUID initialization failure or retry was not handled\n";
        return 1;
    }
    const auto matches = [](const Uuid& generated, std::string_view marker) {
        return generated.to_string() == marker && Uuid::parse(marker) == generated;
    };
    if (!matches(Uuid::random_v4(), "00000000-0000-4000-8000-000000000001"))
    {
        std::cerr << "Custom v4 marker did not round-trip\n";
        return 1;
    }
    if (!matches(Uuid::time_v7(), "00000000-0000-7000-8000-000000000002"))
    {
        std::cerr << "Custom v7 marker did not round-trip\n";
        return 1;
    }
    return 0;
}
