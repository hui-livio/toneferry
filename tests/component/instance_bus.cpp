#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QProcess>
#include <QTemporaryDir>
#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.InstanceBus;
import ToneFerry.Platform.Arch.InstanceLock;

namespace
{
using tone_ferry::platform::arch::InstanceBus;
using tone_ferry::platform::arch::InstanceLock;
namespace domain = tone_ferry::core::domain;
using enum domain::ErrorCode;

const QString kService{QStringLiteral("io.github.hui_livio.ToneFerry.Application")};
const QString kPath{QStringLiteral("/io/github/hui_livio/ToneFerry/Application")};

int serve(const std::filesystem::path& directory, bool offline)
{
    const auto lock{InstanceLock::acquire(directory)};
    if (!lock)
    {
        return 1;
    }
    InstanceBus* listener{};
    auto         bus{InstanceBus::listen(directory, [&](std::vector<std::string> uris) -> domain::Result<void> {
        if (uris.empty())
        {
            std::cout << "activation" << std::endl;
            listener->stop_accepting();
            return {};
        }
        if (uris.front() == "reject")
        {
            return std::unexpected{
                domain::ServiceError{.code_ = InvalidArgument, .messageKey_ = "secret", .safeDetails_ = {}}
            };
        }
        if (uris.front() == "throw")
        {
            throw std::runtime_error{"secret"};
        }
        if (uris.front() == "delay")
        {
            std::cout << "received" << std::endl;
            std::this_thread::sleep_for(std::chrono::milliseconds{2400});
            return {};
        }
        if (uris.size() == InstanceBus::kMaxFiles && uris.front().size() == InstanceBus::kMaxUriBytes)
        {
            std::cout << "boundary" << std::endl;
            return {};
        }
        std::cout << uris.size() << ' ' << uris.front() << ' ' << uris.back() << std::endl;
        return {};
    })};
    if (offline == bus.has_value())
    {
        return 2;
    }
    if (bus)
    {
        listener = bus->get();
    }
    std::cout << "ready" << std::endl;
    return QCoreApplication::exec();
}

QByteArray next_line(QProcess& process)
{
    while (!process.canReadLine())
    {
        REQUIRE(process.waitForReadyRead(3000));
    }
    return process.readLine().trimmed();
}

void start_primary(QProcess& primary, const QString& directory, bool offline = false)
{
    primary.start(QCoreApplication::applicationFilePath(),
                  {offline ? QStringLiteral("--offline") : QStringLiteral("--serve"), directory});
    REQUIRE(primary.waitForStarted());
    REQUIRE(next_line(primary) == "ready");
    auto other{InstanceLock::acquire(directory.toStdString())};
    REQUIRE_FALSE(other);
    REQUIRE(other.error().code_ == Busy);
}

QDBusMessage call(const QString& method, const QVariantList& arguments = {})
{
    auto message{QDBusMessage::createMethodCall(kService, kPath, kService, method)};
    message.setArguments(arguments);
    return QDBusConnection::sessionBus().call(message, QDBus::Block, 1500);
}

TEST_CASE("DESKTOP-02 forwards to the matching process once and refuses commands at shutdown", "[instance-bus]")
{
    QTemporaryDir root;
    REQUIRE(root.isValid());
    const auto directory{root.filePath("user")};
    QProcess   primary;
    start_primary(primary, directory);
    const auto profile{directory.toStdString()};
    const auto state{call("GetState")};
    REQUIRE(state.signature() == "a{sv}");
    const auto fields{qdbus_cast<QVariantMap>(state.arguments().front())};
    REQUIRE(fields.size() == 1);
    REQUIRE(fields.value("profile").toString().size() == 64);
    REQUIRE_FALSE(fields.value("profile").toString().contains(root.path()));

    const auto otherLock{InstanceLock::acquire(root.path().toStdString())};
    REQUIRE(otherLock);
    const auto unrelated{InstanceBus::forward(root.path().toStdString(), {"file:///private"})};
    REQUIRE_FALSE(unrelated);
    CHECK(unrelated.error().code_ == Conflict);
    const auto conflict{InstanceBus::listen(root.path().toStdString(), [](auto) { return domain::Result<void>{}; })};
    CHECK_FALSE(conflict);

    /* en: A repeated URI in a later command must pass through; the command handler owns within-batch deduplication.
       zh_CN: 后续命令再次提交同一 URI 应能送达，批内去重由命令处理器负责。 */
    REQUIRE(InstanceBus::forward(profile + "/.", {"file:///A.flac", "file:///曲目.flac"}));
    REQUIRE(InstanceBus::forward(profile, {"file:///A.flac"}));
    REQUIRE(InstanceBus::forward(profile, {}));
    REQUIRE(next_line(primary) == "2 file:///A.flac file:///曲目.flac");
    REQUIRE(next_line(primary) == "1 file:///A.flac file:///A.flac");
    REQUIRE(next_line(primary) == "activation");
    for (const auto& batch : std::vector<std::vector<std::string>>{{}, {"file:///A.flac"}})
    {
        const auto result{InstanceBus::forward(profile, batch)};
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == Busy);
    }
    primary.kill();
    REQUIRE(primary.waitForFinished());
    CHECK(primary.readAllStandardOutput().isEmpty());
    CHECK(primary.readAllStandardError().isEmpty());
    auto lock{InstanceLock::acquire(profile)};
    REQUIRE(lock);
    for (int attempt{}; attempt < 2; ++attempt)
    {
        REQUIRE(InstanceBus::listen(profile, [](auto) { return domain::Result<void>{}; }));
    }
}

TEST_CASE("DESKTOP-08 bounds both forwarded and raw session messages and redacts errors", "[instance-bus]")
{
    QTemporaryDir root;
    REQUIRE(root.isValid());
    QProcess primary;
    start_primary(primary, root.path());
    const auto        profile{root.path().toStdString()};
    const std::string tooLarge(InstanceBus::kMaxUriBytes + 1, 'x');
    for (const auto& batch :
         std::vector<std::vector<std::string>>{{""},
                                               {std::string{"a\0b", 3}},
                                               {"\xff"},
                                               {tooLarge},
                                               std::vector<std::string>(InstanceBus::kMaxFiles + 1, "a"),
                                               std::vector<std::string>(17, tooLarge.substr(1))})
    {
        const auto result{InstanceBus::forward(profile, batch)};
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == InvalidArgument);
    }

    std::vector<std::string> boundary(InstanceBus::kMaxFiles, "a");
    std::size_t              available{InstanceBus::kMaxBatchBytes - InstanceBus::kMaxFiles};
    for (auto& uri : boundary)
    {
        const auto padding{std::min(available, InstanceBus::kMaxUriBytes - 1)};
        uri.append(padding, 'a');
        available -= padding;
    }
    REQUIRE(available == 0);
    REQUIRE(InstanceBus::forward(profile, boundary));
    REQUIRE(next_line(primary) == "boundary");

    const QString invalid{kService + ".Error.InvalidArgument"};
    for (const auto& files : std::vector<QStringList>{{},
                                                      {""},
                                                      {QString::fromStdString(tooLarge)},
                                                      {"reject"},
                                                      QStringList(InstanceBus::kMaxFiles + 1, "a"),
                                                      QStringList(17, QString(16384, QChar{0x61})),
                                                      QStringList{QString(8192, QChar{0x4e00})}})
    {
        const auto response{call("OpenFiles", {files})};
        CHECK(response.errorName() == invalid);
        CHECK_FALSE(response.errorMessage().contains("secret"));
    }
    CHECK(call("OpenFiles", {"invalid-signature"}).errorName() == invalid);
    CHECK(call("Activate", {12}).errorName() == invalid);
    const auto response{call("OpenFiles", {QStringList{"throw"}})};
    CHECK(response.errorName() == kService + ".Error.Internal");
    CHECK_FALSE(response.errorMessage().contains("secret"));
    REQUIRE(InstanceBus::forward(profile, {}));
    REQUIRE(next_line(primary) == "activation");
    primary.kill();
    REQUIRE(primary.waitForFinished());
}

TEST_CASE("DESKTOP-05 an unconfirmed command is not resubmitted", "[instance-bus]")
{
    QTemporaryDir root;
    REQUIRE(root.isValid());
    QProcess primary;
    start_primary(primary, root.path());
    const auto profile{root.path().toStdString()};
    auto       result{InstanceBus::forward(profile, {"delay"})};
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == OutcomeUnknown);
    REQUIRE(next_line(primary) == "received");
    REQUIRE(InstanceBus::forward(profile, {}));
    REQUIRE(next_line(primary) == "activation");
    primary.kill();
    REQUIRE(primary.waitForFinished());
}

TEST_CASE("DESKTOP-14 no bus leaves the primary lock intact until process exit", "[instance-no-bus]")
{
    QTemporaryDir root;
    REQUIRE(root.isValid());
    QProcess primary;
    start_primary(primary, root.path(), true);
    const auto profile{root.path().toStdString()};
    CHECK_FALSE(InstanceBus::forward(profile, {}));
    CHECK_FALSE(InstanceLock::acquire(profile));
    primary.kill();
    REQUIRE(primary.waitForFinished());
    REQUIRE(InstanceLock::acquire(profile));
}
} /* namespace */

int main(int argc, char** argv)
{
    const QCoreApplication application{argc, argv};
    const auto             arguments{QCoreApplication::arguments()};
    if (arguments.size() == 3 && (arguments.at(1) == "--serve" || arguments.at(1) == "--offline"))
    {
        return serve(arguments.at(2).toStdString(), arguments.at(1) == "--offline");
    }
    return Catch::Session{}.run(argc, argv);
}
