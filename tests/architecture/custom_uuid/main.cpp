import std;
import ToneFerry.Core.Application;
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
    using namespace tone_ferry::core;
    using application::HostOperation;
    for (auto op : {HostOperation::Start, HostOperation::Dispatch, HostOperation::Shutdown})
    {
        int                calls{};
        std::ostringstream sink;
        if (application::run_logged_host_operation(sink, op,
                                                   [&]() -> domain::Result<void> {
                                                       ++calls;
                                                       return {};
                                                   }) ||
            calls != (op == HostOperation::Shutdown) || std::ranges::count(sink.view(), '\n') != 1 ||
            !sink.view().contains("\"requestId\":null") || !sink.view().contains("\"resultCode\":\"Internal\"") ||
            sink.view().contains("private"))
            return 1;
    }
    return 0;
}
