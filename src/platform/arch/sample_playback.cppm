export module ToneFerry.Platform.Arch.SamplePlayback;

import std;
import ToneFerry.Core.Audio.SampleDecoder;
import ToneFerry.Core.Domain;

export namespace tone_ferry::platform::arch
{

/**
 * @brief Decodes the embedded audio sample without opening a device.
 * zh_CN: 读取并解码应用内嵌样例，无需音频设备；播放时在后台调用。
 */
[[nodiscard]] core::domain::Result<core::audio::DecodedSample> decode_sample_resource();

/**
 * @brief Volatile state of the sample preview.
 * zh_CN: 首播预览状态（不持久化）。
 */
enum class SamplePlaybackState : std::uint8_t
{
    Decoding,
    Playing,
    Finished,
    Failed
};

/**
 * @brief Controls Qt playback for the bundled sample.
 * zh_CN: 内嵌样例专用的 Qt 输出控制器；不是生产 IAudioOutput。
 * zh_CN: 控制及状态回调在 Qt 所属线程运行，解码在后台运行。
 */
class SamplePlayback final
{
public:
    /**
     * @brief Deliver an owned UTF-8 status message on the Qt owner thread.
     * zh_CN: 终态消息包含完成或失败原因。
     */
    using Update = std::function<void(SamplePlaybackState, std::string)>;

    /**
     * @brief Registers the receiver of preview state changes.
     * zh_CN: 注册预览状态的接收方。
     */
    explicit SamplePlayback(Update update);
    /**
     * @brief Stops playback and joins the bounded decode worker.
     * zh_CN: 停止播放并等候有界解码退出。
     */
    ~SamplePlayback();
    SamplePlayback(const SamplePlayback&)            = delete;
    SamplePlayback& operator=(const SamplePlayback&) = delete;
    SamplePlayback(SamplePlayback&&)                 = delete;
    SamplePlayback& operator=(SamplePlayback&&)      = delete;

    /**
     * @brief Decodes and plays the bundled sample; ignores repeat requests while busy.
     * zh_CN: 解码并播放内嵌样例；忙碌时忽略重复请求。
     */
    void play();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} /* namespace tone_ferry::platform::arch */
