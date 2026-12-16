module;

#include <QCryptographicHash>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVirtualObject>
#include <QDeadlineTimer>

module ToneFerry.Platform.Arch.InstanceBus;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::platform::arch
{
namespace
{
namespace domain = core::domain;
using enum domain::ErrorCode;

const QString kService{QString::fromUtf8(InstanceBus::kApplicationId.data()) + QStringLiteral(".Application")};
const QString kObjectPath{QStringLiteral("/") + QString{kService}.replace('.', '/')};

std::unexpected<domain::ServiceError> failure(domain::ErrorCode code, const char* key)
{
    return std::unexpected{
        domain::ServiceError{.code_ = code, .messageKey_ = key, .safeDetails_ = {}}
    };
}

QString profile_digest(const std::filesystem::path& directory)
{
    if (!directory.is_absolute() || directory.native().contains('\0'))
    {
        return {};
    }
    /* en: Parent symlinks and lexical aliases may refer to the same lock. Do not disclose the resolved path.
       zh_CN: 父目录符号链接和不同路径写法可能指向同一把锁。不得泄露解析后的路径。 */
    std::error_code error;
    const auto      canonical{std::filesystem::canonical(directory, error)};
    if (error)
    {
        return {};
    }
    const auto digest{QCryptographicHash::hash(QByteArrayView{canonical.native()}, QCryptographicHash::Sha256)};
    return QString::fromLatin1(digest.toHex());
}

bool valid_size(std::size_t bytes, std::size_t& total)
{
    if (!bytes || bytes > InstanceBus::kMaxUriBytes || bytes > InstanceBus::kMaxBatchBytes - total)
    {
        return false;
    }
    total += bytes;
    return true;
}

QDBusMessage request(const QDBusConnection& bus, const QDeadlineTimer& deadline, QDBusMessage message)
{
    const auto remaining{deadline.remainingTime()};
    if (remaining <= 0)
    {
        return {};
    }
    message.setAutoStartService(false);
    return bus.call(message, QDBus::Block, static_cast<int>(remaining));
}

QString service_owner(const QDBusConnection& bus, const QDeadlineTimer& deadline)
{
    const auto driver{QStringLiteral("org.freedesktop.DBus")};
    auto       query{QDBusMessage::createMethodCall(driver, QStringLiteral("/org/freedesktop/DBus"), driver,
                                                    QStringLiteral("GetNameOwner"))};
    query << kService;
    /* en: The primary may hold the lock before registering. Only retry discovery, never a user command.
       zh_CN: 主进程可能持锁后尚未注册。只重试发现服务，不重试用户命令。 */
    while (!deadline.hasExpired())
    {
        const auto reply{request(bus, deadline, query)};
        if (reply.type() == QDBusMessage::ReplyMessage && reply.signature() == QStringLiteral("s"))
        {
            return reply.arguments().front().toString();
        }
        if (reply.errorName() != QStringLiteral("org.freedesktop.DBus.Error.NameHasNoOwner"))
        {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{std::min<qint64>(25, deadline.remainingTime())});
    }
    return {};
}

} /* namespace */

struct InstanceBus::Listener final : QDBusVirtualObject
{
    using Handler = std::function<domain::Result<void>(std::vector<std::string>)>;

    Listener(QString digest, Handler handler) : profile_{std::move(digest)}, handler_{std::move(handler)}
    {
    }

    ~Listener() override
    {
        if (registered_)
        {
            bus_.unregisterService(kService);
            bus_.unregisterObject(kObjectPath);
        }
    }

    bool publish()
    {
        /* en: Export the object before taking the name; never queue behind another profile.
           zh_CN: 先导出对象再占用名称，不能在其他配置实例之后排队。 */
        if (!bus_.isConnected() || !bus_.registerVirtualObject(kObjectPath, this))
        {
            return false;
        }
        registered_ = bus_.registerService(kService);
        if (!registered_)
        {
            bus_.unregisterObject(kObjectPath);
        }
        return registered_;
    }

    QString introspect(const QString&) const override
    {
        return QStringLiteral(R"(<interface name="%1">
<method name="GetState"><arg type="a{sv}" direction="out"/></method>
<method name="Activate"/>
<method name="OpenFiles"><arg name="uris" type="as" direction="in"/></method>
</interface>)")
            .arg(kService);
    }

    bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override
    {
        if (message.interface() != kService)
        {
            return false;
        }
        if (message.member() == QStringLiteral("GetState") && message.signature().isEmpty())
        {
            const QVariantMap state{
                {QStringLiteral("profile"), profile_}
            };
            connection.send(message.createReply(QVariant{state}));
            return true;
        }
        if (message.member() != QStringLiteral("Activate") && message.member() != QStringLiteral("OpenFiles"))
        {
            return false;
        }

        /* en: Only allowlisted error names cross the bus, even if command validation fails or throws.
           zh_CN: 即使命令校验失败或抛异常，总线上也只发送允许的错误名。 */
        auto error{QStringLiteral("Internal")};
        try
        {
            auto result{dispatch(message)};
            if (result)
            {
                connection.send(message.createReply());
                return true;
            }
            if (result.error().code_ == Busy)
            {
                error = QStringLiteral("Busy");
            }
            else if (result.error().code_ == InvalidArgument)
            {
                error = QStringLiteral("InvalidArgument");
            }
        }
        catch (...)
        {
            /* en: Do not propagate arbitrary callback exceptions across the Qt event loop.
               zh_CN: 不让回调的任意异常穿越 Qt 事件循环。 */
        }
        connection.send(message.createErrorReply(kService + QStringLiteral(".Error.") + error, error));
        return true;
    }

    domain::Result<void> dispatch(const QDBusMessage& message)
    {
        if (!accepting_)
        {
            return failure(Busy, "instanceBus.closing");
        }
        if (message.member() == QStringLiteral("Activate") && message.signature().isEmpty())
        {
            return handler_({});
        }
        if (message.member() != QStringLiteral("OpenFiles") || message.signature() != QStringLiteral("as"))
        {
            return failure(InvalidArgument, "instanceBus.signature");
        }
        /* en: Validate the wire input independently; other session clients can bypass the CLI.
           zh_CN: 独立校验总线参数，其他会话客户端可以绕过命令行。 */
        const auto files{message.arguments().front().toStringList()};
        if (files.isEmpty() || std::cmp_greater(files.size(), kMaxFiles))
        {
            return failure(InvalidArgument, "instanceBus.count");
        }
        std::vector<std::string> uris;
        std::size_t              total{};
        for (const auto& file : files)
        {
            if (std::cmp_greater(file.size(), kMaxUriBytes) ||
                !valid_size(uris.emplace_back(file.toStdString()).size(), total))
            {
                return failure(InvalidArgument, "instanceBus.size");
            }
        }
        return handler_(std::move(uris));
    }

    QDBusConnection bus_{QDBusConnection::sessionBus()};
    QString         profile_;
    Handler         handler_;
    bool            registered_{};
    bool            accepting_{true};
};

InstanceBus::InstanceBus(std::unique_ptr<Listener> listener) : listener_{std::move(listener)}
{
}

InstanceBus::~InstanceBus() = default;

void InstanceBus::stop_accepting() noexcept
{
    listener_->accepting_ = false;
}

domain::Result<std::unique_ptr<InstanceBus>> InstanceBus::listen(const std::filesystem::path& dataDirectory,
                                                                 Listener::Handler            handler)
{
    auto profile{profile_digest(dataDirectory)};
    if (profile.isEmpty() || !handler)
    {
        return failure(InvalidArgument, "instanceBus.arguments");
    }
    auto listener{std::make_unique<Listener>(std::move(profile), std::move(handler))};
    if (!listener->publish())
    {
        return failure(Unsupported, "instanceBus.unavailable");
    }
    return std::unique_ptr<InstanceBus>{new InstanceBus{std::move(listener)}};
}

domain::Result<void> InstanceBus::forward(const std::filesystem::path&    dataDirectory,
                                          const std::vector<std::string>& uris)
{
    const auto profile{profile_digest(dataDirectory)};
    if (profile.isEmpty() || uris.size() > kMaxFiles)
    {
        return failure(InvalidArgument, "instanceBus.arguments");
    }
    QStringList files;
    std::size_t total{};
    for (const auto& uri : uris)
    {
        if (!valid_size(uri.size(), total) || uri.contains('\0') || !QByteArrayView{uri}.isValidUtf8())
        {
            return failure(InvalidArgument, "instanceBus.uri");
        }
        files.append(QString::fromStdString(uri));
    }

    const auto bus{QDBusConnection::sessionBus()};
    if (!bus.isConnected())
    {
        return failure(Unsupported, "instanceBus.unavailable");
    }
    const QDeadlineTimer deadline{2000, Qt::PreciseTimer};
    const auto           owner{service_owner(bus, deadline)};
    if (!owner.startsWith(':'))
    {
        return failure(NotFound, "instanceBus.noOwner");
    }
    /* en: Pin both calls to the same unique destination. A replacement process must never inherit an open request.
       zh_CN: 两次调用都指向同一个唯一名称，防止新接管名称的进程收到旧请求。 */
    const auto state{request(bus, deadline,
                             QDBusMessage::createMethodCall(owner, kObjectPath, kService, QStringLiteral("GetState")))};
    if (state.type() != QDBusMessage::ReplyMessage || state.signature() != QStringLiteral("a{sv}"))
    {
        return failure(NotFound, "instanceBus.noState");
    }
    const auto remote{qdbus_cast<QVariantMap>(state.arguments().front()).value(QStringLiteral("profile"))};
    if (remote.metaType() != QMetaType::fromType<QString>() || remote.toString() != profile)
    {
        return failure(Conflict, "instanceBus.profile");
    }

    auto command{QDBusMessage::createMethodCall(
        owner, kObjectPath, kService, files.isEmpty() ? QStringLiteral("Activate") : QStringLiteral("OpenFiles"))};
    if (!files.isEmpty())
    {
        command << files;
    }
    const auto reply{request(bus, deadline, std::move(command))};
    if (reply.type() == QDBusMessage::ReplyMessage && reply.signature().isEmpty())
    {
        return {};
    }
    if (reply.errorName() == kService + QStringLiteral(".Error.Busy"))
    {
        return failure(Busy, "instanceBus.busy");
    }
    if (reply.errorName() == kService + QStringLiteral(".Error.InvalidArgument"))
    {
        return failure(InvalidArgument, "instanceBus.invalid");
    }
    return failure(OutcomeUnknown, "instanceBus.unconfirmed");
}
} /* namespace tone_ferry::platform::arch */
