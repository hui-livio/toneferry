module;

#include <QAudioFormat>
#include <QAudioSink>
#include <QBuffer>
#include <QByteArray>
#include <QElapsedTimer>
#include <QFile>
#include <QFutureWatcher>
#include <QMediaDevices>
#include <QObject>
#include <QString>
#include <QThreadPool>
#include <QTimer>
#include <QtConcurrentRun>

module ToneFerry.Platform.Arch.SamplePlayback;

import std;
import ToneFerry.Core.Audio.SampleDecoder;
import ToneFerry.Core.Domain;

namespace tone_ferry::platform::arch
{
namespace
{

using core::audio::DecodedSample;
using namespace std::chrono_literals;
/* Qt 的处理进度不是硬件播放指针，给已提交的尾音留出有界的排空余量。
 * Qt does not expose a hardware playhead; leave a bounded drain margin for the audible tail. */
constexpr auto kDrainGuard    = 1s;
constexpr auto kOutputTimeout = 8s;
constexpr auto kStallTimeout  = 2s;

} /* namespace */

core::domain::Result<DecodedSample> decode_sample_resource()
{
    /* 仅可读取编译进程序的资源，不接受外部路径。
     * Read only the resource built into the application, never a caller-supplied path. */
    QFile sample(QStringLiteral(":/toneferry/sample.flac"));
    if (!sample.open(QIODevice::ReadOnly))
    {
        return std::unexpected(core::domain::ServiceError{
            .code_        = core::domain::ErrorCode::StreamOpenFailed,
            .messageKey_  = "sample.resource_unavailable",
            .safeDetails_ = {},
        });
    }
    const auto bytes = sample.readAll();
    return core::audio::decode_bundled_sample(
        std::as_bytes(std::span(bytes.constData(), static_cast<std::size_t>(bytes.size()))));
}

class SamplePlayback::Impl final : public QObject
{
public:
    explicit Impl(Update update);
    ~Impl() override;
    void play();

private:
    enum class OutputStop : std::uint8_t
    {
        Drain,
        Discard
    };

    void on_decoded();
    void poll_output();
    void finish(SamplePlaybackState state, const QString& message);
    void stop_output(OutputStop mode);

    Update                                                           update_;
    QFutureWatcher<core::domain::Result<core::audio::DecodedSample>> decode_;
    QThreadPool                                                      worker_;
    QTimer                                                           timer_;
    QElapsedTimer                                                    elapsed_;
    QBuffer                                                          pcm_;
    std::unique_ptr<QAudioSink>                                      sink_;
    qint64                                                           minimumProcessedUSecs_ = 0;
    qint64                                                           playbackUSecs_         = 0;
    qint64                                                           lastProcessedUSecs_    = 0;
    qint64                                                           lastProgressAtUSecs_   = 0;
    bool                                                             busy_                  = false;
};

SamplePlayback::SamplePlayback(Update update) : impl_(std::make_unique<Impl>(std::move(update)))
{
}

SamplePlayback::~SamplePlayback() = default;

void SamplePlayback::play()
{
    impl_->play();
}

SamplePlayback::Impl::Impl(Update update) : update_(std::move(update))
{
    connect(&decode_, &QFutureWatcherBase::finished, this, [this] { on_decoded(); });
    connect(&timer_, &QTimer::timeout, this, [this] { poll_output(); });
}

SamplePlayback::Impl::~Impl()
{
    stop_output(OutputStop::Discard);
    worker_.waitForDone();
}

void SamplePlayback::Impl::play()
{
    if (busy_)
    {
        return;
    }
    busy_ = true;
    update_(SamplePlaybackState::Decoding, tr("Decoding the bundled sample…").toStdString());
    /* 任务不捕获控制器；关闭窗口后，后台解码也不会访问 UI 或输出设备。
     * The task does not capture this controller, so it cannot touch UI or audio after the window closes. */
    decode_.setFuture(QtConcurrent::run(&worker_, decode_sample_resource));
}

void SamplePlayback::Impl::on_decoded()
{
    try
    {
        const auto sample = decode_.result();
        if (!sample)
        {
            finish(SamplePlaybackState::Failed, tr("Could not decode the bundled sample (%1).")
                                                    .arg(QString::fromStdString(sample.error().messageKey_)));
            return;
        }

        QAudioFormat format;
        format.setSampleRate(static_cast<int>(DecodedSample::kFormat.sampleRate_));
        format.setChannelConfig(QAudioFormat::ChannelConfigStereo);
        format.setSampleFormat(QAudioFormat::Int16);
        const auto device = QMediaDevices::defaultAudioOutput();
        if (device.isNull())
        {
            finish(SamplePlaybackState::Failed, tr("No default audio output device is available."));
            return;
        }
        if (!device.isFormatSupported(format))
        {
            finish(SamplePlaybackState::Failed, tr("The default audio device does not support the sample PCM format."));
            return;
        }

        /* 预览仅缓存一段有界样例，由 Qt 从 QBuffer 拉取；不在 UI 线程解码或读取文件。
         * Buffer only the bounded sample and let Qt pull from QBuffer; no file reads or decoding on the UI thread. */
        const auto sampleBytes = static_cast<qsizetype>(sample->pcm_.size());
        const auto guardUSecs  = std::chrono::microseconds(kDrainGuard).count();
        QByteArray playbackData(reinterpret_cast<const char*>(sample->pcm_.data()), sampleBytes);
        /* 用静音隔开最后的有声音频与关流，不改动解码结果或随包素材。
         * Pad the output with silence without changing the decoded sample or bundled asset. */
        playbackData.append(format.bytesForDuration(guardUSecs), '\0');
        pcm_.setData(playbackData);
        if (!pcm_.open(QIODevice::ReadOnly))
        {
            finish(SamplePlaybackState::Failed, tr("Could not open the PCM buffer."));
            return;
        }
        const auto frames      = format.framesForBytes(static_cast<qint32>(playbackData.size()));
        playbackUSecs_         = format.durationForFrames(frames);
        minimumProcessedUSecs_ = format.durationForFrames(frames - 1);
        sink_                  = std::make_unique<QAudioSink>(device, format);
        lastProcessedUSecs_    = 0;
        lastProgressAtUSecs_   = 0;
        elapsed_.start();
        sink_->start(&pcm_);
        if (sink_->state() == QAudio::StoppedState)
        {
            finish(SamplePlaybackState::Failed, tr("Could not start the default audio device."));
            return;
        }
        timer_.start(20ms);
        update_(SamplePlaybackState::Playing, tr("Playing on %1…").arg(device.description()).toStdString());
    }
    catch (const std::exception&)
    {
        finish(SamplePlaybackState::Failed, tr("Could not prepare the bundled sample."));
    }
}

void SamplePlayback::Impl::poll_output()
{
    if (sink_->state() == QAudio::StoppedState)
    {
        finish(SamplePlaybackState::Failed, tr("The audio device stopped before playback finished."));
        return;
    }
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::nanoseconds(elapsed_.nsecsElapsed()));
    const auto processed = sink_->processedUSecs();
    if (processed >= minimumProcessedUSecs_ && elapsed.count() >= playbackUSecs_)
    {
        /* 等到尾部静音也被处理，且实际经过了完整播放时长；不要把 Idle 当作排空信号。
         * Check both the processed guard and elapsed playback time; Idle is not a hardware drain signal. */
        finish(SamplePlaybackState::Finished, tr("Bundled sample playback finished."));
        return;
    }
    if (processed > lastProcessedUSecs_)
    {
        lastProcessedUSecs_  = processed;
        lastProgressAtUSecs_ = elapsed.count();
    }
    /* 后端卡在预缓冲时尽早报错；已提交完成后，继续等待尾部保护时长。
     * Fail early on a stalled backend, but keep the guard time once all PCM has been processed. */
    const auto withoutProgress = elapsed - std::chrono::microseconds(lastProgressAtUSecs_);
    if (processed < minimumProcessedUSecs_ && withoutProgress >= kStallTimeout)
    {
        finish(SamplePlaybackState::Failed, tr("The audio device stopped making playback progress."));
    }
    else if (elapsed >= kOutputTimeout)
    {
        finish(SamplePlaybackState::Failed, tr("Timed out waiting for the audio device."));
    }
}

void SamplePlayback::Impl::finish(SamplePlaybackState state, const QString& message)
{
    stop_output(state == SamplePlaybackState::Finished ? OutputStop::Drain : OutputStop::Discard);
    busy_ = false;
    update_(state, message.toStdString());
}

void SamplePlayback::Impl::stop_output(OutputStop mode)
{
    /* 正常结束使用后端的停止/排空路径；仅中断和失败才丢弃。先停设备，再释放其数据源。
     * Use normal stop/drain at EOF; only aborts discard data. Stop the sink before releasing its source. */
    timer_.stop();
    if (sink_)
    {
        if (mode == OutputStop::Drain)
        {
            sink_->stop();
        }
        else
        {
            (*sink_).reset();
        }
        sink_ = nullptr;
    }
    pcm_.close();
    pcm_.setData(QByteArray{});
}

} /* namespace tone_ferry::platform::arch */
