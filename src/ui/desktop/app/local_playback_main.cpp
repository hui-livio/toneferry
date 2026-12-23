#include <cstdlib>

#include <QApplication>
#include <QDir>
#include <QLocale>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTranslator>
#include <QUrl>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Plugin;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.InstanceBus;
import ToneFerry.Platform.Arch.Mpris;
import ToneFerry.Platform.Arch.MediaControl;
import ToneFerry.Platform.Arch.LocalFileHost;
import ToneFerry.UI.Desktop.LocalProviderPackage;
#ifdef TONE_FERRY_DESKTOP_PIPEWIRE
import ToneFerry.Platform.Arch.PipeWireAudioOutput;
#else
import ToneFerry.Platform.Arch.QtAudioOutput;
#ifdef TONE_FERRY_WSLG_AUDIO
import ToneFerry.Platform.Arch.WslgAudioOutput;
#endif
#endif
import ToneFerry.Platform.Arch.InstanceLock;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.LocalPlayback;

namespace
{
namespace arch    = tone_ferry::platform::arch;
namespace domain  = tone_ferry::core::domain;
namespace desktop = tone_ferry::ui::desktop;
namespace fs      = std::filesystem;
using Bus         = arch::InstanceBus;

std::unexpected<domain::ServiceError> invalid_input()
{
    return std::unexpected(domain::ServiceError{
        .code_ = domain::ErrorCode::InvalidArgument, .messageKey_ = "desktop.invalid_file", .safeDetails_ = {}});
}

/* en: Resolve CLI paths in the sender's working directory. The receiver accepts only local file URIs,
 * never relative paths, authorities, queries or network schemes. Decode exactly once before deduplication.
 * zh_CN: 命令行路径在发送方工作目录解析。接收方只接受本地文件 URI，拒绝相对路径、主机、
 * 查询参数和网络协议。仅解码一次，按解码后的路径去重。 */
domain::Result<std::vector<fs::path>> parse_files(const std::vector<std::string>& inputs, bool fromBus)
{
    std::vector<fs::path> files;
    std::size_t           total{};
    for (const auto& raw : inputs)
    {
        if (raw.empty() || raw.size() > Bus::kMaxUriBytes || raw.size() > Bus::kMaxBatchBytes - total ||
            !QByteArrayView{raw}.isValidUtf8() || raw.contains('\0'))
            return invalid_input();
        total += raw.size();
        const auto value{QString::fromStdString(raw)};
        QString    path;
        if (fromBus || value.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive))
        {
            const QUrl url{value, QUrl::StrictMode};
            if (!url.isValid() || !url.isLocalFile() || !url.authority().isEmpty() || url.hasQuery() ||
                url.hasFragment())
                return invalid_input();
            const auto bytes{QByteArray::fromPercentEncoding(url.path(QUrl::FullyEncoded).toUtf8())};
            if (!bytes.isValidUtf8() || bytes.contains('\0') || !bytes.startsWith('/') || bytes.startsWith("//"))
                return invalid_input();
            path = QString::fromUtf8(bytes);
        }
        else
        {
            if (raw.front() == '-' || (!raw.starts_with('/') && raw.substr(0, raw.find('/')).contains(':')))
                return invalid_input();
            path = value;
        }
        if (!path.endsWith(QStringLiteral(".flac"), Qt::CaseInsensitive))
            return invalid_input();
        /* en: Keep every parent traversal until openat2 has checked the original components.
         * Collapsing link/.. here could silently authorize a different file.
         * zh_CN: 保留每个父目录分量，交由 openat2 核验原始路径。提前折叠 link/.. 可能误授权其他文件。 */
        fs::path file{fs::absolute(path.toStdString())};
        if (!std::ranges::contains(files, file))
            files.push_back(std::move(file));
    }
    return files;
}

domain::Result<std::vector<fs::path>> command_line(std::span<char*> arguments)
{
    std::vector<std::string> inputs;
    for (std::size_t i{}; i < arguments.size(); ++i)
    {
        if (std::string_view{arguments[i]} == "--open")
        {
            ++i;
            if (i == arguments.size())
                return invalid_input();
        }
        if (inputs.size() == Bus::kMaxFiles)
            return invalid_input();
        inputs.emplace_back(arguments[i]);
    }
    auto files{parse_files(inputs, false)};
    if (!files || files->empty())
        return files;
    /* en: Refuse a mislabeled file before creating a profile. Playback must independently authorize
     * the current file on Plugin, since this short header check grants no lasting access.
     * zh_CN: 建立用户目录前拒绝伪装文件。短文件头检查不保留授权，播放时仍由 Plugin 独立授权当前文件。 */
    const domain::OperationContext context{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                           .deadline_ = domain::SteadyTimePoint::clock::now() + std::chrono::seconds{5},
                                           .cancellation_ = {},
                                           .retryBudget_  = {}};
    for (const auto& file : *files)
        if (auto valid{arch::check_local_flac(file, context)}; !valid)
            return std::unexpected{std::move(valid.error())};
    return files;
}

int forward(const fs::path& directory, const std::vector<fs::path>& files)
{
    std::vector<std::string> uris;
    for (const auto& file : files)
        uris.push_back(QUrl::fromLocalFile(QString::fromStdString(file.native())).toEncoded().toStdString());
    if (const auto status{Bus::forward(directory, uris)}; !status)
    {
        std::cerr << "ToneFerry: instanceLock.busy - could not confirm forwarding to the running instance ("
                  << status.error().messageKey_ << ")\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
} /* namespace */

int main(int argc, char** argv)
try
{
    if (argc == 2 && std::string_view{argv[1]} == "--help")
    {
        std::cout << "Usage: toneferry [--help | --version] [[--open] FILE ...]\n"
                     "Open local FLAC paths or file:/// URIs in the same window.\n"
                     "With the desktop closed, use --upgrade-local-provider to install the distributed version\n"
                     "or --rollback-local-provider to restore the previous version.\n";
        return EXIT_SUCCESS;
    }
    if (argc == 2 && std::string_view{argv[1]} == "--version")
    {
        std::cout << "ToneFerry " TONE_FERRY_VERSION "\n";
        return EXIT_SUCCESS;
    }
    using enum desktop::ProviderMaintenance;
    auto action{Startup};
    if (argc == 2 && std::string_view{argv[1]} == "--upgrade-local-provider")
        action = Upgrade;
    if (argc == 2 && std::string_view{argv[1]} == "--rollback-local-provider")
        action = Rollback;
    const bool maintenance{action != Startup};
    auto       files{command_line(std::span{argv, static_cast<std::size_t>(argc)}.subspan(maintenance ? 2 : 1))};
    if (!files)
    {
        std::cerr << "ToneFerry: expected readable local FLAC files. See --help (" << files.error().messageKey_
                  << ")\n";
        return EXIT_FAILURE;
    }
    /* en: Only hand Qt the executable name. A selected path must never become a toolkit option.
       zh_CN: 只向 Qt 传递可执行文件名，避免将选件路径解释为工具包选项。 */
    int                               qtCount{1};
    char*                             qtArgs[]{argv[0], nullptr};
    std::unique_ptr<QCoreApplication> app;
    if (maintenance)
        app = std::make_unique<QCoreApplication>(qtCount, qtArgs);
    else
        app = std::make_unique<QApplication>(qtCount, qtArgs);
    QTranslator translator;
    if (translator.load(QLocale::system(), QStringLiteral("toneferry"), QStringLiteral("_"), QStringLiteral(":/i18n")))
        QCoreApplication::installTranslator(&translator);
    QApplication::setApplicationName(QStringLiteral("ToneFerry"));
    if (!maintenance)
        QApplication::setDesktopFileName(QString::fromUtf8(Bus::kApplicationId.data()));
    namespace plugin = tone_ferry::core::plugin;
    using tone_ferry::core::application::HostOperation;
    using tone_ferry::core::application::run_logged_host_operation;

    const auto base{QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)};
    if (!QDir::isAbsolutePath(base))
    {
        std::cerr << "ToneFerry: no absolute user data directory\n";
        return EXIT_FAILURE;
    }
    const std::filesystem::path dataDirectory{
        QFile::encodeName(QDir{base}.filePath(QStringLiteral("toneferry"))).constData()};
    /* en: Keep the lock until after session destruction; a second desktop must never open the writer.
       zh_CN: 保持实例锁直到会话销毁，第二个桌面进程不得打开写库。 */
    const auto lock{tone_ferry::platform::arch::InstanceLock::acquire(dataDirectory)};
    if (!lock)
    {
        if (!maintenance && lock.error().code_ == domain::ErrorCode::Busy)
            return forward(dataDirectory, *files);
        std::cerr << "ToneFerry: " << lock.error().messageKey_ << '\n';
        return EXIT_FAILURE;
    }
    const auto                              publicKeyBytes{QByteArray::fromHex(TONE_FERRY_PROVIDER_PUBLIC_KEY)};
    std::optional<plugin::Ed25519PublicKey> publicKey;
    if (std::cmp_equal(publicKeyBytes.size(), plugin::Ed25519PublicKey{}.size()))
    {
        std::ranges::copy(publicKeyBytes, publicKey.emplace().begin());
    }
    /* en: Finish offline maintenance and release its sole database connection before starting the session.
     * The lock then keeps the selected slots stable while Plugin rechecks the file on every Worker creation.
     * zh_CN: 离线维护结束且唯一数据库连接释放后再创建会话。实例锁维持选定版本槽不变，
     * Plugin 域每次创建 Worker 都重新检查文件。 */
    const fs::path executableDirectory{QFile::encodeName(QCoreApplication::applicationDirPath()).constData()};
    auto selected{std::async(std::launch::async, desktop::select_local_provider, executableDirectory, dataDirectory,
                             publicKey, action)
                      .get()};
    if (!selected)
        std::cerr << "ToneFerry: " << selected.error().messageKey_ << '\n';
    if (maintenance)
        return selected ? EXIT_SUCCESS : EXIT_FAILURE;
    auto loadPackage{[selected = std::move(selected)]() -> domain::Result<std::vector<std::byte>> {
        if (!selected)
            return std::unexpected{selected.error()};
        return (*selected)();
    }};
    const std::unique_ptr<QTemporaryFile> sample{
        QTemporaryFile::createNativeFile(QStringLiteral(":/toneferry/sample.flac"))};
    /* en: Resolve the worker next to the executable, never from the selected file or search path.
 * zh_CN: 在可执行文件旁定位 Worker，不从选中的文件或搜索路径获取。
 */
    const auto worker{
        QDir{QApplication::applicationDirPath()}.filePath(QStringLiteral("toneferry_quickjs_startup_worker"))};
    arch::LocalPlaybackSession::OutputDiscovery discover;
#ifdef TONE_FERRY_DESKTOP_PIPEWIRE
    discover = arch::discover_pipewire_devices;
    auto output{arch::make_pipewire_audio_output()};
#else
    auto output{[] {
#ifdef TONE_FERRY_WSLG_AUDIO
        /* en: Only the dedicated WSLg socket opts into native Pulse. Respect explicit Qt backend
         * selection and never change an already opened route after failure.
         * zh_CN: 仅 WSLg 专用套接字启用原生 Pulse。尊重显式 Qt 后端选择，已打开路由失败后不换设备。 */
        const auto server{qgetenv("PULSE_SERVER")};
        if ((server == "unix:/mnt/wslg/PulseServer" || server == "/mnt/wslg/PulseServer") &&
            qEnvironmentVariableIsEmpty("QT_AUDIO_BACKEND"))
            return arch::make_wslg_audio_output();
#endif
        return arch::make_qt_audio_output();
    }()};
#endif
    tone_ferry::platform::arch::LocalPlaybackSession session{QFile::encodeName(worker).constData(),
                                                             {},
                                                             publicKey,
                                                             std::move(output),
                                                             dataDirectory,
                                                             std::move(loadPackage),
                                                             std::move(discover)};
    tone_ferry::ui::desktop::PlaybackViewModel       playback{session};
    tone_ferry::ui::desktop::LocalPlayback           shell{
        session, playback,
        sample ? std::filesystem::path{QFile::encodeName(sample->fileName()).constData()} : std::filesystem::path{}};
    const bool started{run_logged_host_operation(std::clog, HostOperation::Start, [&] { return shell.start(); })};
    if (started && !files->empty())
        if (auto accepted{shell.open_files(std::move(*files))}; !accepted)
            std::cerr << "ToneFerry: " << accepted.error().messageKey_ << '\n';
    /* en: The listener borrows the running shell and dies before it. A missing bus never disables local playback.
     * zh_CN: 监听器借用已启动的窗口并先于窗口销毁。缺失总线不影响本地播放。 */
    const auto open{[&shell](std::vector<std::string> uris) -> domain::Result<void> {
        auto batch{parse_files(uris, true)};
        if (!batch)
            return std::unexpected{std::move(batch.error())};
        return shell.open_files(std::move(*batch));
    }};
    auto       bus{Bus::listen(dataDirectory, open)};
    if (!bus)
        std::cerr << "ToneFerry: " << bus.error().messageKey_ << '\n';
    /* en: Media control and file forwarding have independent bus names. Only the window owns
     * completion delivery. A system command wakes that same pump without using widget actions.
     * zh_CN: 媒体控制与文件转发各自注册总线名称。窗口独占回执交付，系统命令只唤醒
     * 同一轮询入口，不模拟控件操作。 */
    auto media{arch::Mpris::listen([&session] { return arch::project_media_state(session.media_snapshot()); },
                                   [&shell, &session, &open](arch::MprisCommand command) -> domain::Result<void> {
                                       using enum arch::MprisAction;
                                       switch (command.action_)
                                       {
                                       case Raise:
                                           return open({});
                                       case Quit:
                                           shell.close_window();
                                           return {};
                                       case OpenUri:
                                           return open({std::move(command.uri_)});
                                       default:
                                           auto result{arch::dispatch_media_command(session, command)};
                                           if (result)
                                               shell.media_command_accepted(command.action_ == Stop);
                                           return result;
                                       }
                                   })};
    if (media)
        shell.set_media_refresh([listener = media->get()] { listener->refresh(); });
    else
        std::cerr << "ToneFerry: " << media.error().messageKey_ << '\n';
    shell.set_bus_availability(bus.has_value(), media.has_value());
    const auto result{QApplication::exec()};
    shell.set_media_refresh({});
    if (media)
        (*media)->stop_accepting();
    if (bus)
        (*bus)->stop_accepting();
    const bool stopped{run_logged_host_operation(std::clog, HostOperation::Shutdown, [&] { return shell.shutdown(); })};
    return started && stopped ? result : EXIT_FAILURE;
}
catch (const tone_ferry::ui::desktop::FluentResourceError&)
{
    std::cerr << "ToneFerry: could not load desktop resources. Check the Fluent-Qt installation.\n";
    return EXIT_FAILURE;
}
catch (const std::exception&)
{
    /* en: Third-party exception messages may contain local paths or other private details.
       zh_CN: 第三方异常消息可能包含本地路径等隐私信息。 */
    std::cerr << "ToneFerry: desktop initialization or execution failed.\n";
    return EXIT_FAILURE;
}
