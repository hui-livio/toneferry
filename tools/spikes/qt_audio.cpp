#include <QAudioSink>
#include <QByteArray>
#include <QCoreApplication>
#include <QMediaDevices>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>

int main(int argc, char* argv[])
{
    using namespace std::chrono_literals;
    const QCoreApplication app(argc, argv);
    const auto             args = QCoreApplication::arguments();
    if (args.size() > 2 || (args.size() == 2 && args[1] != "--play-silence"))
    {
        std::cerr << "Usage: toneferry_qt_audio_spike [--play-silence]\n";
        return EXIT_FAILURE;
    }

    const auto device = QMediaDevices::defaultAudioOutput();
    const auto format = device.preferredFormat();
    if (device.isNull() || !format.isValid() || !device.isFormatSupported(format))
    {
        std::cerr << "Qt Multimedia has no usable default audio output\n";
        return EXIT_FAILURE;
    }
    std::cout << "Default output: " << device.description().toStdString() << ", " << format.sampleRate() << " Hz, "
              << format.channelCount() << " channel(s)\n";
    if (args.size() == 1)
    {
        return EXIT_SUCCESS;
    }

    constexpr auto kProbeDuration = std::chrono::microseconds{200ms};
    const auto     pcmSize        = format.bytesForDuration(kProbeDuration.count());
    const auto     frameSize      = format.bytesPerFrame();
    if (frameSize <= 0 || pcmSize / frameSize < 2)
    {
        std::cerr << "Qt Multimedia could not build a valid PCM probe buffer\n";
        return EXIT_FAILURE;
    }
    const auto frames        = pcmSize / frameSize;
    const auto alignedSize   = frames * frameSize;
    const auto expectedUSecs = format.durationForFrames(frames);
    // 只允许一帧的舍入误差；以实际生成的完整帧数为准。
    // Tolerate one frame of rounding, based on the whole frames actually generated.
    const auto       minimumUSecs = format.durationForFrames(frames - 1);
    const auto       silenceValue = format.sampleFormat() == QAudioFormat::UInt8 ? static_cast<char>(0x80) : '\0';
    const QByteArray silence(alignedSize, silenceValue);
    QAudioSink       sink(device, format);
    auto*            output = sink.start();
    if (output == nullptr)
    {
        std::cerr << "Qt Multimedia could not open the default audio output\n";
        return EXIT_FAILURE;
    }

    qint64 accepted = 0;
    QTimer submit;
    QObject::connect(&submit, &QTimer::timeout, &app, [&] {
        if (sink.state() == QAudio::StoppedState)
        {
            std::cerr << "QAudioSink stopped unexpectedly; error=" << sink.error() << '\n';
            QCoreApplication::exit(EXIT_FAILURE);
            return;
        }
        if (accepted == silence.size())
        {
            const auto processedUSecs = sink.processedUSecs();
            if (sink.state() == QAudio::IdleState && processedUSecs >= minimumUSecs)
            {
                std::cout << "QAudioSink accepted " << accepted << " bytes and reported " << processedUSecs
                          << " us processed (expected " << expectedUSecs << " us)\n";
                QCoreApplication::exit(EXIT_SUCCESS);
            }
            return;
        }

        // 按整帧提交可写部分；每次只推进设备实际接受的字节数。
        // Submit only whole frames that fit and advance by the bytes actually accepted.
        const auto available = std::min<qint64>(sink.bytesFree(), silence.size() - accepted);
        const auto writable  = available - available % frameSize;
        if (writable <= 0)
        {
            return;
        }
        const auto count = output->write(silence.constData() + accepted, writable);
        if (count < 0 || count > writable || count % frameSize != 0)
        {
            std::cerr << "QAudioSink failed to accept frame-aligned PCM\n";
            QCoreApplication::exit(EXIT_FAILURE);
        }
        else
        {
            accepted += count;
        }
    });
    submit.start(5ms);
    QTimer::singleShot(3s, &app, [&] {
        std::cerr << "Timed out waiting for QAudioSink to process PCM (accepted " << accepted << '/' << silence.size()
                  << " bytes, processed " << sink.processedUSecs() << '/' << expectedUSecs << " us, minimum "
                  << minimumUSecs << " us)\n";
        QCoreApplication::exit(EXIT_FAILURE);
    });
    const auto result = QCoreApplication::exec();
    submit.stop();
    sink.stop();
    return result;
}
