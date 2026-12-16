module;

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QTimer>

module ToneFerry.Platform.Arch.Mpris;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::platform::arch
{
namespace
{
namespace domain = core::domain;
using Status     = domain::Result<void>;
using enum MprisAction;
const QString kRoot{QStringLiteral("org.mpris.MediaPlayer2")};
const QString kPlayer{kRoot + QStringLiteral(".Player")};
const QString kProperties{QStringLiteral("org.freedesktop.DBus.Properties")};
const QString kPath{QStringLiteral("/org/mpris/MediaPlayer2")};
const QString kId{QStringLiteral(TONE_FERRY_APPLICATION_ID)};
const QString kService{kRoot + QStringLiteral(".") + kId};
const QString kTrackPrefix{QStringLiteral("/ToneFerry/QueueItem/")};

QDBusMessage reject(const QDBusMessage& call, const QString& name = QStringLiteral("InvalidArgs"))
{
    return call.createErrorReply(QStringLiteral("org.freedesktop.DBus.Error.") + name, name);
}

qlonglong microseconds(std::uint32_t ms)
{
    return static_cast<qlonglong>(ms) * 1000;
}

QVariantMap metadata(const MprisState& state)
{
    if (!state.item_)
        return {};
    /* en: Use the queue entry identity. Reopening the same asset creates a distinct seek target.
     * Only include known metadata, never the source URL or the authorization handle.
     * zh_CN: 使用队列项身份，使同一文件再次打开时获得不同的定位目标。
     * 只发布已知元数据，不提供来源地址或授权句柄。 */
    const auto  id{QString::fromStdString(state.item_->value().to_string()).remove('-')};
    QVariantMap result{
        {QStringLiteral("mpris:trackid"), QVariant::fromValue(QDBusObjectPath{kTrackPrefix + id})}
    };
    if (state.durationMs_)
        result.insert(QStringLiteral("mpris:length"), microseconds(*state.durationMs_));
    if (!state.title_.empty() && !state.title_.contains('/') && !state.title_.contains('\\') &&
        !state.title_.contains('\0'))
        result.insert(QStringLiteral("xesam:title"), QString::fromStdString(state.title_));
    return result;
}

std::optional<domain::QueueItemId> parse_track_id(const QDBusObjectPath& path)
{
    const auto text{path.path()};
    if (!text.startsWith(kTrackPrefix) || text.size() != kTrackPrefix.size() + 32)
        return {};
    auto id{text.sliced(kTrackPrefix.size()).toStdString()};
    if (!std::ranges::all_of(id, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
        return {};
    for (const std::size_t offset : {20U, 16U, 12U, 8U})
        id.insert(offset, 1, '-');
    return domain::Uuid::parse(id).transform([](domain::Uuid value) { return domain::QueueItemId{value}; });
}

QVariantMap root_properties()
{
    return {
        {"Identity",            QStringLiteral("ToneFerry")              },
        {"DesktopEntry",        kId                                      },
        {"CanQuit",             true                                     },
        {"CanRaise",            true                                     },
        {"HasTrackList",        false                                    },
        {"SupportedUriSchemes", QStringList{QStringLiteral("file")}      },
        {"SupportedMimeTypes",  QStringList{QStringLiteral("audio/flac")}}
    };
}

QVariantMap player_properties(const MprisState& state)
{
    const auto loop{state.options_.repeat_};
    return {
        {"PlaybackStatus", state.status_ == MprisStatus::Playing  ? QStringLiteral("Playing")
                           : state.status_ == MprisStatus::Paused ? QStringLiteral("Paused")
                                                                  : QStringLiteral("Stopped")},
        {"LoopStatus",     loop == domain::RepeatMode::All   ? QStringLiteral("Playlist")
                       : loop == domain::RepeatMode::One ? QStringLiteral("Track")
                                                         : QStringLiteral("None")                },
        {"Rate",           1.0                                                                                         },
        {"MinimumRate",    1.0                                                                                         },
        {"MaximumRate",    1.0                                                                                         },
        {"Shuffle",        state.options_.shuffle_                                                                     },
        {"Metadata",       metadata(state)                                                                             },
        {"Volume",         state.options_.muted_ ? 0.0 : static_cast<double>(state.options_.volume_)                   },
        {"Position",       microseconds(state.positionMs_)                                                             },
        {"CanControl",     state.canControl_                                                                           },
        {"CanPlay",        state.canPlay_                                                                              },
        {"CanPause",       state.canPause_                                                                             },
        {"CanSeek",        state.canSeek_                                                                              },
        {"CanGoNext",      state.canGoNext_                                                                            },
        {"CanGoPrevious",  state.canGoPrevious_                                                                        }
    };
}

std::optional<domain::PlaybackOptionsPatch> option_change(const QString& key, const QVariant& value)
{
    domain::PlaybackOptionsPatch change;
    if (key == "Volume" && value.typeId() == QMetaType::Double && std::isfinite(value.toDouble()))
        change.volume_ = static_cast<float>(std::clamp(value.toDouble(), 0.0, 1.0));
    else if (key == "Shuffle" && value.typeId() == QMetaType::Bool)
        change.shuffle_ = value.toBool();
    else if (key == "LoopStatus" && value.typeId() == QMetaType::QString)
    {
        const auto mode{value.toString()};
        if (mode == "None")
            change.repeat_ = domain::RepeatMode::Off;
        else if (mode == "Track")
            change.repeat_ = domain::RepeatMode::One;
        else if (mode == "Playlist")
            change.repeat_ = domain::RepeatMode::All;
        else
            return {};
    }
    else
        return {};
    return change;
}
} /* namespace */

struct Mpris::Listener final : QDBusVirtualObject
{
    using Reader     = std::function<MprisState()>;
    using Dispatcher = std::function<Status(MprisCommand)>;

    Listener(Reader read, Dispatcher dispatch) : read_{std::move(read)}, dispatch_{std::move(dispatch)}
    {
        seeked_.setSingleShot(true);
        seeked_.setInterval(60);
        connect(&seeked_, &QTimer::timeout, this, [this] {
            if (!accepting_)
                return;
            try
            {
                const auto latest{read_()};
                if (!latest.canControl_ || latest.status_ == MprisStatus::Stopped || latest.item_ != state_.item_ ||
                    latest.seekSerial_ != state_.seekSerial_)
                    return;
                auto signal{QDBusMessage::createSignal(kPath, kPlayer, QStringLiteral("Seeked"))};
                signal << seekPosition_;
                bus_.send(signal);
            }
            catch (...)
            {
                /* en: A projection failure must not escape the Qt timer or publish a stale position.
                 * zh_CN: 投影失败时不可把异常带出 Qt 定时器，也不可发布过期位置。 */
            }
        });
    }

    ~Listener() override
    {
        if (registered_)
        {
            bus_.unregisterService(kService);
            bus_.unregisterObject(kPath);
        }
    }

    bool publish()
    {
        if (!bus_.isConnected())
            return false;
        state_    = read_();
        previous_ = player_properties(state_);
        if (!bus_.registerVirtualObject(kPath, this))
            return false;
        registered_ = bus_.registerService(kService);
        if (!registered_)
            bus_.unregisterObject(kPath);
        return registered_;
    }

    QString introspect(const QString&) const override
    {
        return QStringLiteral(R"(<interface name="org.mpris.MediaPlayer2">
<method name="Raise"/>
<method name="Quit"/>
<property name="CanQuit" type="b" access="read"/>
<property name="CanRaise" type="b" access="read"/>
<property name="HasTrackList" type="b" access="read"/>
<property name="Identity" type="s" access="read"/>
<property name="DesktopEntry" type="s" access="read"/>
<property name="SupportedUriSchemes" type="as" access="read"/>
<property name="SupportedMimeTypes" type="as" access="read"/>
</interface>
<interface name="org.mpris.MediaPlayer2.Player">
<method name="Play"/>
<method name="Pause"/>
<method name="PlayPause"/>
<method name="Stop"/>
<method name="Next"/>
<method name="Previous"/>
<method name="Seek"><arg direction="in" type="x" name="Offset"/></method>
<method name="SetPosition"><arg direction="in" type="o" name="TrackId"/><arg direction="in" type="x" name="Position"/></method>
<method name="OpenUri"><arg direction="in" type="s" name="Uri"/></method>
<signal name="Seeked"><arg name="Position" type="x"/></signal>
<property name="PlaybackStatus" type="s" access="read"/>
<property name="LoopStatus" type="s" access="readwrite"/>
<property name="Rate" type="d" access="readwrite"/>
<property name="Shuffle" type="b" access="readwrite"/>
<property name="Metadata" type="a{sv}" access="read"/>
<property name="Volume" type="d" access="readwrite"/>
<property name="Position" type="x" access="read"><annotation name="org.freedesktop.DBus.Property.EmitsChangedSignal" value="false"/></property>
<property name="MinimumRate" type="d" access="read"/>
<property name="MaximumRate" type="d" access="read"/>
<property name="CanControl" type="b" access="read"/>
<property name="CanSeek" type="b" access="read"/>
<property name="CanPlay" type="b" access="read"/>
<property name="CanPause" type="b" access="read"/>
<property name="CanGoNext" type="b" access="read"/>
<property name="CanGoPrevious" type="b" access="read"/>
</interface>)");
    }

    QDBusMessage submit(const QDBusMessage& call, MprisCommand command)
    {
        /* en: Reply only with stable error categories. Internal keys and user input stay in process.
         * zh_CN: 只用稳定错误类别响应，内部消息键和用户输入留在本进程。 */
        auto result{dispatch_(std::move(command))};
        if (result)
            return call.createReply();
        if (result.error().code_ == domain::ErrorCode::InvalidArgument)
            return reject(call);
        return reject(call, QStringLiteral("Failed"));
    }

    QDBusMessage property_request(const QDBusMessage& call)
    {
        const auto method{call.member()};
        /* en: List initialization would wrap the argument list as one QVariant.
         * zh_CN: 列表初始化会把整个参数列表再包装成单个 QVariant。 */
        const auto args = call.arguments();
        if (!((method == "GetAll" && call.signature() == "s") || (method == "Get" && call.signature() == "ss") ||
              (method == "Set" && call.signature() == "ssv")))
            return reject(call);
        const auto interface{args[0].toString()};
        if (interface != kRoot && interface != kPlayer)
            return reject(call, QStringLiteral("UnknownInterface"));
        const auto values{interface == kRoot ? root_properties() : player_properties(read_())};
        if (method == "GetAll")
            return call.createReply(QVariant{values});
        const auto key{args[1].toString()};
        if (!values.contains(key))
            return reject(call, QStringLiteral("UnknownProperty"));
        if (method == "Get")
            return call.createReply(QVariant::fromValue(QDBusVariant{values.value(key)}));
        if (interface == kRoot || (key != "Volume" && key != "Shuffle" && key != "LoopStatus" && key != "Rate"))
            return reject(call, QStringLiteral("PropertyReadOnly"));
        const auto value{args[2].value<QDBusVariant>().variant()};
        if (key == "Rate")
            return value.typeId() == QMetaType::Double ? call.createReply() : reject(call);
        const auto patch{option_change(key, value)};
        if (!patch)
            return reject(call);
        return submit(call, {.action_ = Options, .options_ = *patch});
    }

    QDBusMessage request(const QDBusMessage& call)
    {
        if (!accepting_)
            return reject(call, QStringLiteral("Failed"));
        if (call.interface() == kProperties)
            return property_request(call);
        const auto method{call.member()};
        if (call.interface() == kRoot)
        {
            if (method == "Raise" || method == "Quit")
                return call.signature().isEmpty() ? submit(call, {.action_ = method == "Raise" ? Raise : Quit})
                                                  : reject(call);
        }
        else if (call.interface() == kPlayer)
        {
            static const QMap<QString, MprisAction> kCommands{
                {"Play",      Play     },
                {"Pause",     Pause    },
                {"PlayPause", PlayPause},
                {"Stop",      Stop     },
                {"Next",      Next     },
                {"Previous",  Previous }
            };
            if (auto command{kCommands.constFind(method)}; command != kCommands.cend())
                return call.signature().isEmpty() ? submit(call, {.action_ = command.value()}) : reject(call);
            const auto args = call.arguments();
            if (method == "Seek")
                return call.signature() == "x" ? submit(call, {.action_ = Seek, .microseconds_ = args[0].toLongLong()})
                                               : reject(call);
            if (method == "SetPosition")
            {
                if (call.signature() != "ox")
                    return reject(call);
                const auto id{parse_track_id(args[0].value<QDBusObjectPath>())};
                if (!id)
                    return call.createReply();
                return submit(call, {.action_ = SetPosition, .microseconds_ = args[1].toLongLong(), .item_ = id});
            }
            if (method == "OpenUri")
            {
                if (call.signature() != "s")
                    return reject(call);
                auto uri{args[0].toString().toStdString()};
                if (uri.empty() || uri.size() > 16 * 1024)
                    return reject(call);
                return submit(call, {.action_ = OpenUri, .uri_ = std::move(uri)});
            }
        }
        return reject(call, QStringLiteral("UnknownMethod"));
    }

    bool handleMessage(const QDBusMessage& call, const QDBusConnection& connection) override
    {
        if (call.interface() != kProperties && call.interface() != kRoot && call.interface() != kPlayer)
            return false;
        try
        {
            connection.send(request(call));
        }
        catch (...)
        {
            connection.send(reject(call, QStringLiteral("Failed")));
        }
        return true;
    }

    void refresh()
    {
        if (!accepting_)
            return;
        auto state{read_()};
        /* en: Coalesce completed seeks. Retire the old target immediately on track change, stop or disable.
         * zh_CN: 合并已完成的连续定位。换曲、停止或停用时立即撤销旧目标。 */
        const bool active{state.item_ && state.canControl_ && state.status_ != MprisStatus::Stopped};
        if (!active || state.item_ != state_.item_)
            seeked_.stop();
        if (active && state_.seekSerial_ != state.seekSerial_)
        {
            seekPosition_ = microseconds(state.positionMs_);
            seeked_.start();
        }
        /* en: Position is read on demand. A clock tick alone must not rebuild the Qt property maps.
         * zh_CN: 按需读取位置。只有时钟推进时不重建 Qt 属性表。 */
        state_.positionMs_ = state.positionMs_;
        state_.seekSerial_ = state.seekSerial_;
        if (state_ == state)
            return;
        state_ = std::move(state);
        auto        current{player_properties(state_)};
        QVariantMap changed;
        for (auto it{current.cbegin()}; it != current.cend(); ++it)
            if (it.key() != "Position" && previous_.value(it.key()) != it.value())
                changed.insert(it.key(), it.value());
        previous_ = std::move(current);
        if (!changed.isEmpty())
        {
            auto signal{QDBusMessage::createSignal(kPath, kProperties, QStringLiteral("PropertiesChanged"))};
            signal << kPlayer << changed << QStringList{};
            bus_.send(signal);
        }
    }

    Reader          read_;
    Dispatcher      dispatch_;
    QDBusConnection bus_{QDBusConnection::sessionBus()};
    QVariantMap     previous_;
    MprisState      state_;
    QTimer          seeked_;
    qlonglong       seekPosition_{};
    bool            registered_{};
    bool            accepting_{true};
};

Mpris::Mpris(std::unique_ptr<Listener> listener) : listener_{std::move(listener)}
{
}

Mpris::~Mpris() = default;

core::domain::Result<std::unique_ptr<Mpris>> Mpris::listen(Listener::Reader read, Listener::Dispatcher dispatch)
{
    if (!read || !dispatch)
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::InvalidArgument, .messageKey_ = "mpris.arguments", .safeDetails_ = {}});
    auto listener{std::make_unique<Listener>(std::move(read), std::move(dispatch))};
    if (!listener->publish())
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::Unsupported, .messageKey_ = "mpris.unavailable", .safeDetails_ = {}});
    return std::unique_ptr<Mpris>{new Mpris{std::move(listener)}};
}

void Mpris::refresh()
{
    listener_->refresh();
}

void Mpris::stop_accepting() noexcept
{
    listener_->accepting_ = false;
    listener_->seeked_.stop();
}

} /* namespace tone_ferry::platform::arch */
