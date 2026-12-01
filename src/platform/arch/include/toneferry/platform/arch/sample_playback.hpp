#pragma once

#include "toneferry/core/audio/sample_decoder.hpp"

#include <QAudioSink>
#include <QBuffer>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QObject>
#include <QString>
#include <QThreadPool>
#include <QTimer>

#include <cstdint>
#include <functional>
#include <memory>

namespace toneferry::platform::arch {

/// 读取并解码应用内嵌样例，无需音频设备；播放时在后台调用。
/// Loads and decodes the embedded sample without an audio device; playback calls this on a worker.
[[nodiscard]] core::domain::Result<core::audio::DecodedSample> decodeSampleResource();

/// 首播预览状态（不持久化）。 / Volatile state of the sample preview.
enum class SamplePlaybackState : std::uint8_t { Decoding, Playing, Finished, Failed };

/// 内嵌样例专用的 Qt 输出控制器；不是生产 IAudioOutput。
/// Qt playback controller for the bundled sample only; not a production IAudioOutput.
/// 控制及状态回调在 Qt 所属线程运行，解码在后台运行。
/// Control and status callbacks run on the owning Qt thread; decoding runs in a worker.
class SamplePlayback final : public QObject {
public:
    /// 终态消息包含完成或失败原因。 / Terminal updates include the completion or failure message.
    using Update = std::function<void(SamplePlaybackState, const QString&)>;

    /// 注册预览状态的接收方。 / Registers the receiver of preview state changes.
    explicit SamplePlayback(Update update);
    /// 停止播放并等候有界解码退出。 / Stops playback and joins the bounded decode worker.
    ~SamplePlayback() override;

    /// 解码并播放内嵌样例；忙碌时忽略重复请求。
    /// Decodes and plays the bundled sample; ignores repeat requests while busy.
    void play();

private:
    enum class OutputStop : std::uint8_t { Drain, Discard };

    void onDecoded();
    void pollOutput();
    void finish(SamplePlaybackState state, const QString& message);
    void stopOutput(OutputStop mode);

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

}  // namespace toneferry::platform::arch
