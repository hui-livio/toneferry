#include <cstdlib>

#include <QApplication>
#include <QDir>
#include <QTemporaryFile>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.Arch.QtAudioOutput;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.LocalPlayback;

int main(int argc, char** argv)
{
    const QApplication app{argc, argv};
    QApplication::setApplicationName(QStringLiteral("ToneFerry"));
    namespace plugin = tone_ferry::core::plugin;
    using tone_ferry::core::application::HostOperation;
    using tone_ferry::core::application::run_logged_host_operation;

    const auto                              publicKeyBytes{QByteArray::fromHex(TONE_FERRY_PROVIDER_PUBLIC_KEY)};
    std::optional<plugin::Ed25519PublicKey> publicKey;
    if (std::cmp_equal(publicKeyBytes.size(), plugin::Ed25519PublicKey{}.size()))
    {
        std::ranges::copy(publicKeyBytes, publicKey.emplace().begin());
    }
    QFile                  package{QStringLiteral(":/toneferry/local-provider.zip")};
    std::vector<std::byte> archive;
    if (publicKey && package.open(QIODevice::ReadOnly) &&
        std::cmp_less_equal(package.size(), plugin::kOfficialPluginArchiveMaxBytes))
    {
        const auto bytes{package.readAll()};
        const auto view{std::as_bytes(std::span{bytes.constData(), static_cast<std::size_t>(bytes.size())})};
        archive.assign(view.begin(), view.end());
    }
    const std::unique_ptr<QTemporaryFile> sample{
        QTemporaryFile::createNativeFile(QStringLiteral(":/toneferry/sample.flac"))};
    /* en: Resolve the worker next to the executable, never from the selected file or search path.
 * zh_CN: 在可执行文件旁定位 Worker，不从选中的文件或搜索路径获取。
 */
    const auto worker{
        QDir{QApplication::applicationDirPath()}.filePath(QStringLiteral("toneferry_quickjs_startup_worker"))};
    tone_ferry::platform::arch::LocalPlaybackSession session{QFile::encodeName(worker).constData(), std::move(archive),
                                                             publicKey,
                                                             tone_ferry::platform::arch::make_qt_audio_output()};
    tone_ferry::ui::desktop::LocalPlayback           shell{
        session,
        sample ? std::filesystem::path{QFile::encodeName(sample->fileName()).constData()} : std::filesystem::path{}};
    const bool started{run_logged_host_operation(std::clog, HostOperation::Start, [&] { return shell.start(); })};
    const auto result{QApplication::exec()};
    const bool stopped{run_logged_host_operation(std::clog, HostOperation::Shutdown, [&] { return shell.shutdown(); })};
    return started && stopped ? result : EXIT_FAILURE;
}
