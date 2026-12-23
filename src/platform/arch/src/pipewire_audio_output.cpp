module;

#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/utils/json.h>
#include <spa/utils/string.h>

module ToneFerry.Platform.Arch.PipeWireAudioOutput;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Audio.Detail.OutputState;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.Detail.QtOutputBuffer;

namespace tone_ferry::platform::arch
{
namespace
{
namespace audio  = core::audio;
namespace domain = core::domain;
using audio::detail::OutputState;

auto unavailable()
{
    return audio::detail::error(domain::ErrorCode::AudioDeviceUnavailable, "audio.device_unavailable");
}

class LoopGuard
{
public:
    explicit LoopGuard(pw_thread_loop* loop) : loop_{loop}
    {
        pw_thread_loop_lock(loop_);
    }

    ~LoopGuard()
    {
        pw_thread_loop_unlock(loop_);
    }

    LoopGuard(const LoopGuard&)            = delete;
    LoopGuard& operator=(const LoopGuard&) = delete;

private:
    pw_thread_loop* loop_;
};

template <typename Sample> void scale(std::span<std::byte> bytes, float gain) noexcept
{
    while (!bytes.empty())
    {
        Sample sample{};
        std::memcpy(&sample, bytes.data(), sizeof(sample));
        sample = static_cast<Sample>(sample * gain);
        std::memcpy(bytes.data(), &sample, sizeof(sample));
        bytes = bytes.subspan(sizeof(sample));
    }
}

/* en: All registry changes and link checks run under the playback loop lock.
   zh_CN: 注册表变化和链接核对都在播放循环锁保护下执行。 */
using LinkedSink = std::atomic<std::shared_ptr<const audio::OutputDeviceView>>;

class Graph
{
    struct Sink
    {
        audio::OutputDeviceView device_;
        std::string             serial_;
    };

public:
    Graph(pw_thread_loop* loop, std::atomic_bool& lost, LinkedSink& linked) : loop_{loop}, lost_{lost}, linked_{linked}
    {
        coreEvents_.version = PW_VERSION_CORE_EVENTS;
        coreEvents_.done    = [](void* data, std::uint32_t id, int seq) noexcept {
            auto& graph{*static_cast<Graph*>(data)};
            if (id == PW_ID_CORE && seq == graph.sequence_)
            {
                graph.done_ = true;
                pw_thread_loop_signal(graph.loop_, false);
            }
        };
        coreEvents_.error = [](void* data, std::uint32_t id, int, int, const char*) noexcept {
            if (id == PW_ID_CORE)
                static_cast<Graph*>(data)->fail();
        };
        registryEvents_.version = PW_VERSION_REGISTRY_EVENTS;
        registryEvents_.global  = [](void* data, std::uint32_t id, std::uint32_t, const char* type,
                                     std::uint32_t version, const spa_dict* props) noexcept {
            auto& graph{*static_cast<Graph*>(data)};
            try
            {
                if (props)
                    graph.add(id, type, version, props);
            }
            catch (...)
            {
                graph.fail();
            }
        };
        registryEvents_.global_remove = [](void* data, std::uint32_t id) noexcept {
            auto& graph{*static_cast<Graph*>(data)};
            if (id == graph.fixed_)
                graph.fail();
            graph.sinks_.erase(id);
            graph.links_.erase(id);
            graph.publish();
        };
        metadataEvents_.version  = PW_VERSION_METADATA_EVENTS;
        metadataEvents_.property = [](void* data, std::uint32_t subject, const char* key, const char*,
                                      const char* value) noexcept {
            if (subject == PW_ID_CORE && (!key || std::string_view{key} == "default.audio.sink"))
            {
                auto& name{static_cast<Graph*>(data)->defaultName_};
                if (!key || !value ||
                    spa_json_str_object_find(value, std::strlen(value), "name", name.data(), name.size()) <= 0)
                    name.front() = 0;
            }
            return 0;
        };
    }

    Graph(const Graph&)            = delete;
    Graph& operator=(const Graph&) = delete;

    ~Graph()
    {
        if (metadata_)
            pw_proxy_destroy(reinterpret_cast<pw_proxy*>(metadata_));
        if (registry_)
            pw_proxy_destroy(reinterpret_cast<pw_proxy*>(registry_));
        if (core_)
            pw_core_disconnect(core_);
        if (context_)
            pw_context_destroy(context_);
    }

    bool discover(timespec& deadline)
    {
        context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
        if (!context_ || !(core_ = pw_context_connect(context_, nullptr, 0)))
            return false;
        pw_core_add_listener(core_, &coreHook_, &coreEvents_, this);
        registry_ = pw_core_get_registry(core_, PW_VERSION_REGISTRY, 0);
        if (!registry_ || pw_registry_add_listener(registry_, &registryHook_, &registryEvents_, this) < 0)
            return false;
        /* en: The metadata subscription is created in the first round. Its initial values arrive in the second.
           zh_CN: 第一轮在发现元数据时订阅，第二轮等待初始值送达。 */
        return sync(deadline) && sync(deadline);
    }

    audio::DeviceList devices() const
    {
        audio::DeviceList result;
        for (const auto& [id, sink] : sinks_)
        {
            result.push_back(sink.device_);
            result.back().isSystemDefault_ = sink.device_.deviceId_ == defaultName_.data();
        }
        return result;
    }

    bool pin(const std::string& name, pw_properties* props)
    {
        /* en: Resolve a stable name to a unique live serial so a replacement cannot inherit the route.
           zh_CN: 将稳定名称解析到本次唯一的存活序列号，避免同名替代设备继承路由。 */
        for (const auto& [id, sink] : sinks_)
        {
            if (sink.device_.deviceId_ != name)
                continue;
            if (fixed_ != PW_ID_ANY || sink.serial_.empty())
                return false;
            fixed_ = id;
            if (pw_properties_set(props, PW_KEY_TARGET_OBJECT, sink.serial_.c_str()) < 0)
                return false;
        }
        return fixed_ != PW_ID_ANY && pw_properties_set(props, "node.dont-fallback", "true") >= 0 &&
               pw_properties_set(props, PW_KEY_NODE_DONT_RECONNECT, "true") >= 0 &&
               pw_properties_set(props, "node.dont-move", "true") >= 0;
    }

    bool verify(std::uint32_t source, timespec& deadline, std::string& name)
    {
        if (source == PW_ID_ANY || !sync(deadline))
            return false;
        source_ = source;
        publish();
        for (const auto& [id, link] : links_)
        {
            if (link.first != source)
                continue;
            if (fixed_ != PW_ID_ANY && link.second != fixed_)
                return false;
            if (auto target{sinks_.find(link.second)}; target != sinks_.end())
                name = target->second.device_.displayName_;
        }
        return fixed_ == PW_ID_ANY || !name.empty();
    }

private:
    void publish() noexcept
    {
        if (source_ == PW_ID_ANY)
            return;
        /* en: Migration can temporarily split channels across sinks. Publish only a single confirmed
         * target and never infer the stream destination from the policy default.
         * zh_CN: 迁移期间声道可能暂时分属多个设备。只发布唯一确认的目标，不从系统默认策略推断流向。 */
        std::uint32_t target{PW_ID_ANY};
        for (const auto& [id, link] : links_)
        {
            if (link.first != source_)
                continue;
            if (target != PW_ID_ANY && target != link.second)
            {
                linked_.store(nullptr);
                return;
            }
            target = link.second;
        }
        auto sink{sinks_.find(target)};
        if (sink == sinks_.end() || lost_.load())
        {
            linked_.store(nullptr);
            return;
        }
        try
        {
            const auto& device{sink->second.device_};
            if (auto previous{linked_.load()};
                previous && previous->deviceId_ == device.deviceId_ && previous->displayName_ == device.displayName_)
                return;
            linked_.store(std::make_shared<const audio::OutputDeviceView>(device));
        }
        catch (...)
        {
            linked_.store(nullptr);
        }
    }

    void fail() noexcept
    {
        lost_.store(true);
        pw_thread_loop_signal(loop_, false);
    }

    bool sync(timespec& deadline)
    {
        done_     = false;
        sequence_ = pw_core_sync(core_, PW_ID_CORE, sequence_);
        if (sequence_ < 0)
            return false;
        while (!done_ && !lost_.load())
            if (pw_thread_loop_timed_wait_full(loop_, &deadline) < 0)
                return false;
        return !lost_.load();
    }

    void add(std::uint32_t id, std::string_view type, std::uint32_t version, const spa_dict* props)
    {
        const auto get{[props](const char* key) {
            const char* value{spa_dict_lookup(props, key)};
            return value ? value : "";
        }};
        if (type == PW_TYPE_INTERFACE_Node && std::string_view{get(PW_KEY_MEDIA_CLASS)} == "Audio/Sink")
        {
            const auto* name{get(PW_KEY_NODE_NAME)};
            const auto* description{get(PW_KEY_NODE_DESCRIPTION)};
            if (*name)
                sinks_[id] = Sink{
                    {name, *description ? description : name, false},
                    get(PW_KEY_OBJECT_SERIAL)
                };
            publish();
        }
        else if (type == PW_TYPE_INTERFACE_Metadata && !metadata_ &&
                 std::string_view{get(PW_KEY_METADATA_NAME)} == "default")
        {
            metadata_ = static_cast<pw_metadata*>(pw_registry_bind(
                registry_, id, PW_TYPE_INTERFACE_Metadata, std::min<std::uint32_t>(version, PW_VERSION_METADATA), 0));
            if (metadata_)
                pw_metadata_add_listener(metadata_, &metadataHook_, &metadataEvents_, this);
        }
        else if (type == PW_TYPE_INTERFACE_Link)
        {
            std::uint32_t source{}, target{};
            if (!spa_atou32(get(PW_KEY_LINK_OUTPUT_NODE), &source, 10) ||
                !spa_atou32(get(PW_KEY_LINK_INPUT_NODE), &target, 10))
                return;
            if (fixed_ != PW_ID_ANY && source == source_ && target != fixed_)
                fail();
            links_[id] = {source, target};
            if (source == source_)
                publish();
        }
    }

    pw_thread_loop*                                                  loop_;
    std::atomic_bool&                                                lost_;
    LinkedSink&                                                      linked_;
    pw_context*                                                      context_{};
    pw_core*                                                         core_{};
    pw_registry*                                                     registry_{};
    pw_metadata*                                                     metadata_{};
    pw_core_events                                                   coreEvents_{};
    pw_registry_events                                               registryEvents_{};
    pw_metadata_events                                               metadataEvents_{};
    spa_hook                                                         coreHook_{}, registryHook_{}, metadataHook_{};
    int                                                              sequence_{};
    bool                                                             done_{};
    std::uint32_t                                                    fixed_{PW_ID_ANY};
    std::uint32_t                                                    source_{PW_ID_ANY};
    std::array<char, 1024>                                           defaultName_{};
    std::map<std::uint32_t, Sink>                                    sinks_;
    std::map<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>> links_;
};

class PipeWireOutput final : public audio::IAudioOutput
{
public:
    PipeWireOutput()
    {
        pw_init(nullptr, nullptr);
        events_.version       = PW_VERSION_STREAM_EVENTS;
        events_.state_changed = [](void* data, pw_stream_state, pw_stream_state state, const char*) noexcept {
            auto& output{*static_cast<PipeWireOutput*>(data)};
            output.streaming_ = state == PW_STREAM_STATE_STREAMING;
            if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED)
                output.lost_.store(true);
            pw_thread_loop_signal(output.loop_.get(), false);
        };
        events_.process = [](void* data) noexcept { static_cast<PipeWireOutput*>(data)->process(); };
    }

    ~PipeWireOutput() override
    {
        close();
        pw_deinit();
    }

    audio::DeviceList enumerate_devices() const override
    {
        return discover_pipewire_devices({});
    }

    static audio::DeviceList discover(const std::stop_token& stop)
    {
        if (stop.stop_requested())
            return {};
        PipeWireOutput snapshot;
        snapshot.loop_.reset(pw_thread_loop_new("toneferry-devices", nullptr));
        if (!snapshot.loop_ || pw_thread_loop_start(snapshot.loop_.get()) < 0)
            return {};
        snapshot.started_ = true;
        /* en: Share the wait lock to avoid losing cancellation between the predicate and sleep.
         * Destroy the guard before unregistering the callback, which may itself be waiting for the lock.
         * zh_CN: 与等待共用锁，避免在判断条件与休眠之间丢失取消信号。先释放锁再注销回调，
         * 因为回调本身可能正在等锁。 */
        const std::stop_callback wake{stop, [&snapshot]() noexcept {
                                          LoopGuard guard{snapshot.loop_.get()};
                                          snapshot.lost_.store(true);
                                          pw_thread_loop_signal(snapshot.loop_.get(), false);
                                      }};
        LoopGuard                guard{snapshot.loop_.get()};
        if (stop.stop_requested())
            return {};
        timespec deadline{};
        auto&    graph{snapshot.graph_.emplace(snapshot.loop_.get(), snapshot.lost_, snapshot.linked_)};
        if (pw_thread_loop_get_time(snapshot.loop_.get(), &deadline, 2'000'000'000) < 0 || !graph.discover(deadline))
            return {};
        return stop.stop_requested() ? audio::DeviceList{} : graph.devices();
    }

    audio::OptionalDevice default_device() const override
    {
        for (auto& device : enumerate_devices())
            if (device.isSystemDefault_)
                return device;
        return {};
    }

    std::shared_ptr<const audio::OutputDeviceView> linked_device() const noexcept override
    {
        return lost_.load() ? nullptr : linked_.load();
    }

    std::string opened_device_name() const override
    {
        return openedName_;
    }

    domain::Result<audio::PcmFormat> open(audio::DeviceSelection selection, audio::PcmFormat requested) override
    {
        if (state_.is_open())
            return OutputState::invalid_state();
        const bool fixed{selection.mode_ == audio::DeviceRouteMode::Fixed};
        if (fixed && (selection.deviceId_.empty() || selection.deviceId_.contains('\0')))
            return audio::detail::error(domain::ErrorCode::InvalidArgument, "audio.invalid_device_id");
        if (!fixed && selection.mode_ != audio::DeviceRouteMode::FollowSystemDefault)
            return audio::detail::error(domain::ErrorCode::InvalidArgument, "audio.invalid_route_mode");
        if (!std::in_range<int>(requested.sampleRate_))
            return audio::detail::error(domain::ErrorCode::InvalidArgument, "audio.invalid_pcm_format");
        auto result{state_.open(requested)};
        if (!result)
            return result;
        loop_.reset(pw_thread_loop_new("toneferry-output", nullptr));
        if (!loop_ || !(started_ = pw_thread_loop_start(loop_.get()) >= 0) ||
            !connect_stream(requested, fixed ? &selection.deviceId_ : nullptr))
        {
            close();
            return unavailable();
        }
        return result;
    }

    audio::Status start() override
    {
        if (lost_.load())
            return unavailable();
        if (!state_.is_open() || state_.is_running())
            return OutputState::invalid_state();
        constexpr std::size_t kBufferFrames{8192};
        LoopGuard             guard{loop_.get()};
        if (!buffer_)
            buffer_.emplace(state_.format(), kBufferFrames);
        if (pw_stream_set_active(stream_.get(), true) < 0 || lost_.load())
            return unavailable();
        return state_.start();
    }

    audio::WriteResult submit_pcm(audio::PcmView pcm) noexcept override
    {
        /* en: Only Audio changes the buffer lifetime. The SPSC write never takes the loop lock.
           zh_CN: 只有 Audio 域改变缓冲生命周期，单生产者单消费者写入不获取循环锁。 */
        if (lost_.load())
            return {0, audio::WriteStatus::DeviceUnavailable};
        if (auto status{state_.validate_write(pcm)}; status != audio::WriteStatus::Ok)
            return {0, status};
        return buffer_->write(pcm);
    }

    domain::Result<audio::OutputTiming> query_timing() const override
    {
        if (!state_.is_open())
            return OutputState::invalid_state();
        if (lost_.load())
            return unavailable();
        return buffer_ ? buffer_->timing() : audio::OutputTiming{};
    }

    audio::Status pause() override
    {
        if (!state_.is_running())
            return OutputState::invalid_state();
        LoopGuard guard{loop_.get()};
        if (lost_.load() || pw_stream_set_active(stream_.get(), false) < 0)
            return unavailable();
        return state_.pause();
    }

    audio::Status stop() override
    {
        if (!state_.is_open())
            return OutputState::invalid_state();
        LoopGuard  guard{loop_.get()};
        const auto inactive{pw_stream_set_active(stream_.get(), false)};
        const auto flushed{pw_stream_flush(stream_.get(), false)};
        buffer_.reset();
        auto result{state_.stop()};
        if (inactive < 0 || flushed < 0 || lost_.load())
            return unavailable();
        return result;
    }

    void close() noexcept override
    {
        /* en: Join outside the loop lock before releasing callback data.
           zh_CN: 在循环锁外等待线程退出，再释放回调所需数据。 */
        if (started_)
            pw_thread_loop_stop(loop_.get());
        started_ = false;
        stream_.reset();
        graph_.reset();
        linked_.store(nullptr);
        openedName_.clear();
        loop_.reset();
        buffer_.reset();
        state_.close();
        streaming_ = false;
        lost_.store(false);
    }

    audio::Status set_volume(float gain) override
    {
        if (auto result{OutputState::validate_volume(gain)}; !result)
            return result;
        gain_.store(gain);
        return {};
    }

private:
    bool connect_stream(audio::PcmFormat format, const std::string* fixed)
    {
        LoopGuard guard{loop_.get()};
        timespec  deadline{};
        auto&     graph{graph_.emplace(loop_.get(), lost_, linked_)};
        if (pw_thread_loop_get_time(loop_.get(), &deadline, 2'000'000'000) < 0 || !graph.discover(deadline))
            return false;
        auto* props{pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE,
                                      "Music", nullptr)};
        if (!props)
            return false;
        if (fixed && !graph.pin(*fixed, props))
        {
            pw_properties_free(props);
            return false;
        }
        stream_.reset(pw_stream_new_simple(pw_thread_loop_get_loop(loop_.get()), "ToneFerry", props, &events_, this));
        if (!stream_)
            return false;
        spa_audio_info_raw info{};
        info.rate     = format.sampleRate_;
        info.format   = format.sampleType_ == audio::SampleType::Float32 ? SPA_AUDIO_FORMAT_F32 : SPA_AUDIO_FORMAT_S16;
        info.channels = format.layout_ == audio::ChannelLayout::Mono ? 1 : 2;
        info.position[0] = info.channels == 1 ? SPA_AUDIO_CHANNEL_MONO : SPA_AUDIO_CHANNEL_FL;
        if (info.channels == 2)
            info.position[1] = SPA_AUDIO_CHANNEL_FR;
        std::array<std::uint8_t, 1024> storage{};
        spa_pod_builder                builder{};
        spa_pod_builder_init(&builder, storage.data(), storage.size());
        const auto* pod{spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};
        /* en: No RT_PROCESS. Callbacks share the loop lock with controls. An unlinked node can
           reach PAUSED, so require STREAMING before accepting a default route.
           zh_CN: 不启用 RT_PROCESS，回调与控制共用循环锁。未连接的节点也能进入 PAUSED，
           因此确认进入 STREAMING 后才接受默认路由。 */
        constexpr auto flags{static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS)};
        if (!pod || pw_stream_connect(stream_.get(), PW_DIRECTION_OUTPUT, PW_ID_ANY, flags, &pod, 1) < 0)
            return false;
        while (!streaming_ && !lost_.load())
        {
            if (pw_thread_loop_timed_wait_full(loop_.get(), &deadline) < 0)
                return false;
        }
        return !lost_.load() && graph.verify(pw_stream_get_node_id(stream_.get()), deadline, openedName_) &&
               pw_stream_set_active(stream_.get(), false) >= 0;
    }

    void process() noexcept
    {
        auto* buffer{pw_stream_dequeue_buffer(stream_.get())};
        if (!buffer)
            return;
        auto*      plane{buffer->buffer && buffer->buffer->n_datas ? buffer->buffer->datas : nullptr};
        const auto stride{state_.format().bytes_per_frame()};
        if (!plane || !plane->data || !plane->chunk || plane->maxsize < stride)
        {
            pw_stream_return_buffer(stream_.get(), buffer);
            lost_.store(true);
            return;
        }
        const auto frames{
            std::min<std::uint64_t>(plane->maxsize / stride, buffer->requested ? buffer->requested : 256)};
        std::span bytes{static_cast<std::byte*>(plane->data), static_cast<std::size_t>(frames * stride)};
        if (state_.is_running() && buffer_ && !lost_.load())
        {
            buffer_->fill(bytes);
            const auto gain{gain_.load()};
            if (gain != 1.0F)
            {
                if (state_.format().sampleType_ == audio::SampleType::Float32)
                    scale<float>(bytes, gain);
                else
                    scale<std::int16_t>(bytes, gain);
            }
        }
        else
            std::ranges::fill(bytes, std::byte{});
        plane->chunk->offset = 0;
        plane->chunk->stride = static_cast<std::int32_t>(stride);
        plane->chunk->size   = static_cast<std::uint32_t>(bytes.size());
        buffer->size         = frames;
        if (pw_stream_queue_buffer(stream_.get(), buffer) < 0)
            lost_.store(true);
    }

    LinkedSink                                                         linked_;
    std::optional<Graph>                                               graph_;
    std::string                                                        openedName_;
    OutputState                                                        state_;
    pw_stream_events                                                   events_{};
    std::unique_ptr<pw_thread_loop, decltype(&pw_thread_loop_destroy)> loop_{nullptr, pw_thread_loop_destroy};
    std::unique_ptr<pw_stream, decltype(&pw_stream_destroy)>           stream_{nullptr, pw_stream_destroy};
    std::optional<detail::QtOutputBuffer>                              buffer_;
    std::atomic<float>                                                 gain_{1.0F};
    std::atomic_bool                                                   lost_{};
    bool                                                               streaming_{};
    bool                                                               started_{};
};
} /* namespace */

core::audio::DeviceList discover_pipewire_devices(std::stop_token stop)
{
    auto devices{PipeWireOutput::discover(stop)};
    if (stop.stop_requested())
        return {};
    return devices;
}

std::unique_ptr<core::audio::IAudioOutput> make_pipewire_audio_output()
{
    return std::make_unique<PipeWireOutput>();
}

} /* namespace tone_ferry::platform::arch */
