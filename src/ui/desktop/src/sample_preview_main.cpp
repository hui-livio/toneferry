#include <QApplication>
#include <QCoreApplication>
#include <QLabel>
#include <QPushButton>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <cstdio>
#include <cstdlib>

import std;
import ToneFerry.Platform.Arch.SamplePlayback;

namespace
{

int check_sample_resource(int& argc, char* argv[])
{
    // 资源冒烟测试不加载图形或音频后端，并复用播放的资源解码入口。
    // The smoke test loads no GUI or audio backend and shares the playback resource decoder.
    const QCoreApplication app(argc, argv);
    const auto             sample = tone_ferry::platform::arch::decode_sample_resource();
    if (!sample)
    {
        QTextStream(stderr) << "Could not decode the bundled sample ("
                            << QString::fromStdString(sample.error().messageKey_) << ").\n";
        return EXIT_FAILURE;
    }
    QTextStream(stdout) << "Decoded " << sample->frame_count() << " embedded PCM frames.\n";
    return EXIT_SUCCESS;
}

}  // namespace

int main(int argc, char* argv[])
{
    if (argc == 2 && std::string_view(argv[1]) == "--check-sample")
    {
        return check_sample_resource(argc, argv);
    }

    using namespace std::chrono_literals;
    using tone_ferry::platform::arch::SamplePlayback;
    using tone_ferry::platform::arch::SamplePlaybackState;

    const QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("ToneFerry Sample Preview"));
    const auto args     = QApplication::arguments();
    const bool playOnce = args.size() == 2 && args[1] == QStringLiteral("--play-once");
    if (args.size() != 1 && !playOnce)
    {
        QTextStream(stderr) << "Usage: toneferry_sample_preview [--play-once | --check-sample]\n";
        return EXIT_FAILURE;
    }
    if (playOnce)
    {
        QApplication::setQuitOnLastWindowClosed(false);
    }

    QWidget window;
    window.setWindowTitle(QApplication::applicationName());
    auto* layout = new QVBoxLayout(&window);
    auto* play   = new QPushButton(QApplication::translate("SamplePreview", "Play bundled sample"), &window);
    auto* status = new QLabel(QApplication::translate("SamplePreview", "Offline sample ready."), &window);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(play);
    layout->addWidget(status);
    window.adjustSize();

    SamplePlayback playback([&](SamplePlaybackState state, std::string message) {
        const auto text = QString::fromStdString(message);
        status->setText(text);
        const bool terminal = state == SamplePlaybackState::Finished || state == SamplePlaybackState::Failed;
        play->setEnabled(terminal);
        if (playOnce)
        {
            QTextStream(state == SamplePlaybackState::Failed ? stderr : stdout) << text << Qt::endl;
            if (terminal)
            {
                QApplication::exit(state == SamplePlaybackState::Finished ? EXIT_SUCCESS : EXIT_FAILURE);
            }
        }
    });
    QObject::connect(play, &QPushButton::clicked, &window, [&] { playback.play(); });
    window.show();
    if (playOnce)
    {
        // 诊断模式走与用户点击相同的按钮路径。
        // Diagnostic mode follows the same button path as a user click.
        QTimer::singleShot(0ms, play, &QPushButton::click);
        QTimer::singleShot(12s, &app, [] {
            QTextStream(stderr) << "Timed out waiting for sample playback.\n";
            QApplication::exit(EXIT_FAILURE);
        });
    }
    return QApplication::exec();
}
