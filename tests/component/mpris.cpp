#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QEventLoop>
#include <QTimer>
#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Application;
import ToneFerry.Platform.Arch.MediaControl;
import ToneFerry.Platform.Arch.Mpris;

namespace
{
namespace domain = tone_ferry::core::domain;
using tone_ferry::platform::arch::Mpris;
using tone_ferry::platform::arch::MprisAction;
using tone_ferry::platform::arch::MprisCommand;
using tone_ferry::platform::arch::MprisState;
using tone_ferry::platform::arch::MprisStatus;
using enum MprisAction;
const QString kRoot{QStringLiteral("org.mpris.MediaPlayer2")};
const QString kPlayer{kRoot + QStringLiteral(".Player")};
const QString kProperties{QStringLiteral("org.freedesktop.DBus.Properties")};
const QString kPath{QStringLiteral("/org/mpris/MediaPlayer2")};
const QString kService{kRoot + QStringLiteral(".io.github.hui_livio.ToneFerry")};
const QString kTrack{QStringLiteral("/ToneFerry/QueueItem/0000000011112222aaaabbccddeeff00")};

class Receiver final : public QObject
{
    Q_OBJECT
public:
    QList<QDBusMessage> changed_;
    QList<QDBusMessage> seeks_;

public slots:

    void changed(const QDBusMessage& message)
    {
        changed_.push_back(message);
    }

    void seeked(const QDBusMessage& message)
    {
        seeks_.push_back(message);
    }
};

void wait_for_signals()
{
    QEventLoop loop;
    QTimer::singleShot(140, &loop, &QEventLoop::quit);
    loop.exec();
}

QDBusConnection client()
{
    /* en: Keep the client on a different unique bus connection to exercise the wire signatures.
     * zh_CN: 客户端持有另一条带唯一名称的总线连接，实际验证线上类型签名。 */
    return QDBusConnection::connectToBus(QDBusConnection::SessionBus, "toneferry-mpris-client");
}

QDBusMessage call(const QString& interface, const QString& method, const QVariantList& arguments = {})
{
    auto request{QDBusMessage::createMethodCall(kService, kPath, interface, method)};
    request.setAutoStartService(false);
    request.setArguments(arguments);
    return client().call(request, QDBus::BlockWithGui, 1000);
}

QVariant get(const QString& key)
{
    auto reply{call(kProperties, "Get", {kPlayer, key})};
    INFO(reply.errorName().toStdString());
    REQUIRE(reply.signature() == "v");
    return reply.arguments().first().value<QDBusVariant>().variant();
}

QDBusMessage set(const QString& key, const QVariant& value)
{
    return call(kProperties, "Set", {kPlayer, key, QVariant::fromValue(QDBusVariant{value})});
}

QVariantMap properties(const QString& interface)
{
    const auto reply{call(kProperties, "GetAll", {interface})};
    INFO(reply.errorName().toStdString());
    REQUIRE(reply.signature() == "a{sv}");
    return qdbus_cast<QVariantMap>(reply.arguments().first());
}

struct Fixture
{
    MprisState state_{.status_ = MprisStatus::Playing,
                      .item_ = domain::QueueItemId{domain::Uuid::parse("00000000-1111-2222-aaaa-bbccddeeff00").value()},
                      .title_      = "第一首.flac",
                      .durationMs_ = 6000,
                      .positionMs_ = 1200,
                      .canControl_ = true,
                      .canPlay_    = true,
                      .canPause_   = true,
                      .canSeek_    = true,
                      .canGoNext_  = true};
    std::vector<MprisCommand> commands_;
    std::unique_ptr<Mpris>    service_;

    bool outputMissing_{};

    void start()
    {
        auto server{Mpris::listen(
            [&] { return state_; },
            [&](MprisCommand command) -> domain::Result<void> {
                if (command.uri_ == "reject")
                    return std::unexpected(domain::ServiceError{
                        .code_ = domain::ErrorCode::InvalidArgument, .messageKey_ = "secret", .safeDetails_ = {}});
                if (command.uri_ == "throw")
                    throw std::runtime_error{"secret"};
                if (outputMissing_ && (command.action_ == Play || command.action_ == PlayPause))
                    return std::unexpected(domain::ServiceError{.code_ = domain::ErrorCode::AudioDeviceUnavailable,
                                                                .messageKey_  = "secret",
                                                                .safeDetails_ = {}});
                commands_.push_back(std::move(command));
                return {};
            })};
        REQUIRE(server);
        service_ = std::move(*server);
    }
};

TEST_CASE("DESKTOP-10 MPRIS exports root and typed public player properties", "[mpris]")
{
    Fixture f;
    f.start();
    const auto xml{call("org.freedesktop.DBus.Introspectable", "Introspect")};
    REQUIRE(xml.signature() == "s");
    const auto description{xml.arguments().front().toString()};
    CHECK(description.contains(kPlayer));
    CHECK(description.contains(kProperties));
    CHECK(description.contains("SetPosition"));
    CHECK(description.contains("Seeked"));
    const auto root{properties(kRoot)};
    CHECK(root.value("Identity").toString() == "ToneFerry");
    CHECK(root.value("DesktopEntry").toString() == "io.github.hui_livio.ToneFerry");
    CHECK(root.value("CanRaise").toBool());
    CHECK(root.value("CanQuit").toBool());
    CHECK_FALSE(root.value("HasTrackList").toBool());
    CHECK(root.value("SupportedUriSchemes").toStringList() == QStringList{"file"});
    CHECK(root.value("SupportedMimeTypes").toStringList() == QStringList{"audio/flac"});
    const auto p{properties(kPlayer)};
    REQUIRE(p.size() == 15);
    for (const auto* key : {"CanPlay", "CanPause", "CanGoNext", "CanControl", "CanSeek"})
        CHECK(p.value(key).toBool());
    CHECK_FALSE(p.value("CanGoPrevious").toBool());
    CHECK(p.value("PlaybackStatus").toString() == "Playing");
    CHECK(p.value("Position").typeId() == QMetaType::LongLong);
    CHECK(p.value("Position").toLongLong() == 1200000);
    const auto metadata{qdbus_cast<QVariantMap>(p.value("Metadata"))};
    REQUIRE(metadata.size() == 3);
    CHECK(metadata.value("xesam:title").toString() == "第一首.flac");
    CHECK(metadata.value("mpris:length").typeId() == QMetaType::LongLong);
    CHECK(metadata.value("mpris:length").toLongLong() == 6000000);
    CHECK(metadata.value("mpris:trackid").value<QDBusObjectPath>().path() == kTrack);
    f.state_.positionMs_ = std::numeric_limits<std::uint32_t>::max();
    CHECK(get("Position").toLongLong() == 4294967295000LL);
    f.state_.durationMs_.reset();
    f.state_.title_ = "/secret/file.flac";
    const auto minimal{qdbus_cast<QVariantMap>(get("Metadata"))};
    CHECK(minimal.size() == 1);
    CHECK(minimal.contains("mpris:trackid"));
    f.state_.item_.reset();
    CHECK(qdbus_cast<QVariantMap>(get("Metadata")).isEmpty());
    CHECK(call(kProperties, "Get", {kRoot, "Position"}).errorName().endsWith(".UnknownProperty"));
    CHECK(call(kProperties, "GetAll", {"unknown"}).errorName().endsWith(".UnknownInterface"));
}

TEST_CASE("DESKTOP-03 DESKTOP-12 MPRIS hands off one action for each valid request", "[mpris]")
{
    Fixture f;
    f.start();
    for (const auto& [name, action] : std::array<std::pair<QString, MprisAction>, 8>{
             {{"Play", Play},
              {"Pause", Pause},
              {"PlayPause", PlayPause},
              {"Next", Next},
              {"Previous", Previous},
              {"Stop", Stop},
              {"Raise", Raise},
              {"Quit", Quit}}
    })
    {
        const auto interface{(action == Raise || action == Quit) ? kRoot : kPlayer};
        CHECK(call(interface, name, {42}).errorName().endsWith(".InvalidArgs"));
        REQUIRE(call(interface, name).type() == QDBusMessage::ReplyMessage);
        REQUIRE(f.commands_.size() == 1);
        CHECK(f.commands_.back().action_ == action);
        f.commands_.clear();
    }
    CHECK(call(kPlayer, "Seek", {1}).type() == QDBusMessage::ErrorMessage);
    CHECK(call(kPlayer, "SetPosition", {kTrack, 10LL}).type() == QDBusMessage::ErrorMessage);
    for (const auto& path : {QString{"/Other"}, kTrack.toUpper(), kTrack + "0"})
        CHECK(call(kPlayer, "SetPosition", {QVariant::fromValue(QDBusObjectPath{path}), 42LL}).type() ==
              QDBusMessage::ReplyMessage);
    CHECK(f.commands_.empty());
    REQUIRE(call(kPlayer, "SetPosition", {QVariant::fromValue(QDBusObjectPath{kTrack}), 2356789LL}).type() ==
            QDBusMessage::ReplyMessage);
    REQUIRE(f.commands_.size() == 1);
    CHECK(f.commands_.back().item_ == f.state_.item_);
    CHECK(f.commands_.back().action_ == SetPosition);
    CHECK(f.commands_.back().microseconds_ == 2356789);
    for (const auto delta : {std::numeric_limits<qlonglong>::min(), std::numeric_limits<qlonglong>::max()})
    {
        REQUIRE(call(kPlayer, "Seek", {delta}).type() == QDBusMessage::ReplyMessage);
        CHECK(f.commands_.back().action_ == Seek);
        CHECK(f.commands_.back().microseconds_ == delta);
    }
    REQUIRE(call(kPlayer, "OpenUri", {"file:///selected.flac"}).type() == QDBusMessage::ReplyMessage);
    CHECK(f.commands_.back().action_ == OpenUri);
    CHECK(f.commands_.back().uri_ == "file:///selected.flac");
    for (const auto& input : {QString{"reject"}, QString{"throw"}, QString{}, QString(17000, QChar{'a'})})
    {
        auto error{call(kPlayer, "OpenUri", {input})};
        CHECK(error.type() == QDBusMessage::ErrorMessage);
        CHECK_FALSE(error.errorMessage().contains("secret"));
    }
}

TEST_CASE("RAL-RACE-09 queued SetPosition retains the original track across handoff", "[mpris]")
{
    using tone_ferry::core::application::SeekCommand;
    using tone_ferry::platform::arch::resolve_media_seek;
    Fixture f;
    f.start();
    const auto send = [](const QString& path) {
        REQUIRE(call(kPlayer, "SetPosition", {QVariant::fromValue(QDBusObjectPath{path}), 2356789LL}).type() ==
                QDBusMessage::ReplyMessage);
    };
    send(kTrack);
    REQUIRE(f.commands_.size() == 1);
    REQUIRE(f.commands_.front().item_ == f.state_.item_);
    /* en: Defer dispatch across the item change. Both items allow the target, so only the ID can reject it.
       zh_CN: 暂缓分发直到当前项改变。两项均允许该位置，只有标识不匹配才能拒绝旧请求。 */
    f.state_.item_       = domain::QueueItemId{domain::Uuid::parse("11111111-1111-2222-aaaa-bbccddeeff00").value()};
    f.state_.positionMs_ = 750;
    REQUIRE(std::holds_alternative<std::monostate>(resolve_media_seek(f.state_, f.commands_.front())));
    CHECK(get("Position").toLongLong() == 750000);
    send(QStringLiteral("/ToneFerry/QueueItem/1111111111112222aaaabbccddeeff00"));
    REQUIRE(f.commands_.size() == 2);
    const auto accepted{resolve_media_seek(f.state_, f.commands_.back())};
    REQUIRE(std::holds_alternative<SeekCommand>(accepted));
    CHECK(std::get<SeekCommand>(accepted).expectedItem_ == f.state_.item_);
    CHECK(std::get<SeekCommand>(accepted).positionMs_ == 2356);
}

TEST_CASE("AUDIO-08 MPRIS retains the interrupted position until resume is confirmed", "[mpris]")
{
    Fixture f;
    f.start();
    f.state_.status_     = MprisStatus::Paused;
    f.state_.positionMs_ = 1000;
    f.state_.canPause_   = false;
    f.outputMissing_     = true;
    f.service_->refresh();
    const auto checkInterrupted = [] {
        const auto view{properties(kPlayer)};
        CHECK(view.value("PlaybackStatus").toString() == "Paused");
        CHECK(view.value("Position").toLongLong() == 1000000);
        CHECK(view.value("CanPlay").toBool());
        CHECK_FALSE(view.value("CanPause").toBool());
        const auto metadata{qdbus_cast<QVariantMap>(view.value("Metadata"))};
        CHECK(metadata.value("mpris:trackid").value<QDBusObjectPath>().path() == kTrack);
    };
    checkInterrupted();
    const auto denied{call(kPlayer, "Play")};
    REQUIRE(denied.errorName().endsWith(".Failed"));
    CHECK_FALSE(denied.errorMessage().contains("secret"));
    checkInterrupted();

    /* en: Device return and command admission cannot replace a confirmed playback snapshot.
       zh_CN: 设备重现和命令受理均不能替代已确认的播放快照。 */
    f.outputMissing_ = false;
    f.service_->refresh();
    CHECK(f.commands_.empty());
    checkInterrupted();
    REQUIRE(call(kPlayer, "PlayPause").type() == QDBusMessage::ReplyMessage);
    REQUIRE(f.commands_.size() == 1);
    CHECK(f.commands_.front().action_ == PlayPause);
    checkInterrupted();
    f.state_.status_   = MprisStatus::Playing;
    f.state_.canPause_ = true;
    f.service_->refresh();
    CHECK(get("PlaybackStatus").toString() == "Playing");
    CHECK(get("Position").toLongLong() == 1000000);
}

TEST_CASE("DESKTOP-13 MPRIS property writes preserve the committed state until delivery", "[mpris]")
{
    Fixture f;
    f.state_.options_.volume_ = 0.625F;
    f.state_.options_.muted_  = true;
    f.start();
    for (const auto* key : {"MinimumRate", "MaximumRate", "Rate"})
        CHECK(get(key).toDouble() == 1.0);
    CHECK(set("Rate", 2.0).type() == QDBusMessage::ReplyMessage);
    CHECK(set("CanPlay", false).errorName().endsWith(".PropertyReadOnly"));
    CHECK(set("Volume", 1).errorName().endsWith(".InvalidArgs"));
    CHECK(set("Volume", std::numeric_limits<double>::infinity()).errorName().endsWith(".InvalidArgs"));
    CHECK(set("Volume", std::numeric_limits<double>::quiet_NaN()).errorName().endsWith(".InvalidArgs"));
    CHECK(set("Shuffle", "false").errorName().endsWith(".InvalidArgs"));
    CHECK(set("LoopStatus", "All").errorName().endsWith(".InvalidArgs"));
    REQUIRE(f.commands_.empty());
    CHECK(get("Volume").toDouble() == 0.0);
    for (const auto volume : {-1.0, 0.0, 0.5, 1.5})
    {
        REQUIRE(set("Volume", volume).type() == QDBusMessage::ReplyMessage);
        const auto& command{f.commands_.back()};
        REQUIRE(command.action_ == Options);
        REQUIRE(command.options_.volume_);
        CHECK(*command.options_.volume_ == static_cast<float>(std::clamp(volume, 0.0, 1.0)));
        CHECK_FALSE(command.options_.muted_);
        CHECK(get("Volume").toDouble() == 0.0);
    }
    REQUIRE(set("Shuffle", true).type() == QDBusMessage::ReplyMessage);
    CHECK(f.commands_.back().options_.shuffle_ == true);
    for (const auto& [name, mode] : std::array<std::pair<QString, domain::RepeatMode>, 3>{
             {{"Playlist", domain::RepeatMode::All},
              {"Track", domain::RepeatMode::One},
              {"None", domain::RepeatMode::Off}}
    })
    {
        REQUIRE(set("LoopStatus", name).type() == QDBusMessage::ReplyMessage);
        CHECK(f.commands_.back().options_.repeat_ == mode);
        f.state_.options_.repeat_ = mode;
        CHECK(get("LoopStatus").toString() == name);
    }
}

TEST_CASE("DESKTOP-04 MPRIS sends only changed properties and coalesces discontinuities", "[mpris]")
{
    Fixture f;
    f.start();
    Receiver signalsReceived;
    REQUIRE(client().connect(kService, kPath, kPlayer, "Seeked", &signalsReceived, SLOT(seeked(QDBusMessage))));
    REQUIRE(client().connect(kService, kPath, kProperties, "PropertiesChanged", &signalsReceived,
                             SLOT(changed(QDBusMessage))));
    REQUIRE(get("Position").toLongLong() == 1200000);
    for (int tick{}; tick < 20; ++tick)
    {
        f.state_.positionMs_ += 10;
        f.service_->refresh();
    }
    f.state_.positionMs_ = 3500;
    f.state_.status_     = MprisStatus::Paused;
    ++f.state_.seekSerial_;
    f.service_->refresh();
    f.state_.positionMs_ = 2500;
    ++f.state_.seekSerial_;
    f.service_->refresh();
    wait_for_signals();
    REQUIRE(signalsReceived.seeks_.size() == 1);
    CHECK(signalsReceived.seeks_.first().signature() == "x");
    CHECK(signalsReceived.seeks_.first().arguments().first().toLongLong() == 2500000);
    REQUIRE(signalsReceived.changed_.size() == 1);
    auto message{signalsReceived.changed_.first()};
    REQUIRE(message.signature() == "sa{sv}as");
    CHECK(message.arguments()[0].toString() == kPlayer);
    const auto changed{qdbus_cast<QVariantMap>(message.arguments()[1])};
    REQUIRE(changed.size() == 1);
    CHECK(changed.value("PlaybackStatus").toString() == "Paused");
    f.state_.positionMs_ = 5000;
    ++f.state_.seekSerial_;
    f.service_->refresh();
    f.state_.item_ = domain::QueueItemId{domain::Uuid::random_v4()};
    f.service_->refresh();
    wait_for_signals();
    CHECK(signalsReceived.seeks_.size() == 1);
    REQUIRE(signalsReceived.changed_.size() == 2);
    CHECK(qdbus_cast<QVariantMap>(signalsReceived.changed_.back().arguments()[1]).contains("Metadata"));
    ++f.state_.seekSerial_;
    f.service_->refresh();
    f.service_->stop_accepting();
    wait_for_signals();
    CHECK(signalsReceived.seeks_.size() == 1);
    CHECK(call(kPlayer, "Play").type() == QDBusMessage::ErrorMessage);
    CHECK(f.commands_.empty());
}

TEST_CASE("DESKTOP-05 MPRIS never takes a conflicting name or queues behind an existing owner", "[mpris]")
{
    Fixture f;
    REQUIRE(client().registerService(kService));
    CHECK_FALSE(Mpris::listen([] { return MprisState{}; }, [](auto) { return domain::Result<void>{}; }));
    REQUIRE(client().unregisterService(kService));
    f.start();
    REQUIRE(get("PlaybackStatus").toString() == "Playing");
    f.service_.reset();
    f.start();
    REQUIRE(get("PlaybackStatus").toString() == "Playing");
}

TEST_CASE("DESKTOP-05 MPRIS degrades when the session bus is unavailable", "[mpris-offline]")
{
    CHECK_FALSE(Mpris::listen([] { return MprisState{}; }, [](auto) { return domain::Result<void>{}; }));
}
} /* namespace */

int main(int argc, char** argv)
{
    const QCoreApplication application{argc, argv};
    return Catch::Session{}.run(argc, argv);
}

#include "mpris.moc"
