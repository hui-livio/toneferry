module ToneFerry.UI.Desktop.OutputPreferences;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Application;
import ToneFerry.Core.Data;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

namespace tone_ferry::ui::desktop
{
void OutputPreferences::refresh()
{
    if (busy())
        return;
    try
    {
        /* en: A live session already owns a checked connection. Read on its Database lane in parallel
         * with discovery. Neither task borrows this page or waits for the other during teardown.
         * zh_CN: 活动会话已有校验过的连接。由 Database 域读取偏好，同时后台枚举设备。
         * 两项操作均不借用页面，关停时也不互相等待。 */
        const bool managed{session_.owns_settings()};
        if (managed)
        {
            auto reply{std::make_shared<std::promise<std::optional<std::string>>>()};
            route_ = reply->get_future();
            if (!session_.read_output([reply](core::domain::Result<std::string> id) noexcept {
                    if (id)
                        reply->set_value(std::move(*id));
                    else
                        reply->set_value(std::nullopt);
                }))
            {
                rejected_ = true;
                return;
            }
        }
        std::packaged_task<Snapshot(std::stop_token)> task{
            [managed, path = session_.preferences_path(),
             discover = session_.output_discovery()](std::stop_token stop) {
                Snapshot result;
                if (path.empty())
                    return result;
                if (discover)
                    result.devices_ = discover(stop);
                if (stop.stop_requested())
                    return result;
                std::erase_if(result.devices_,
                              [](const auto& item) { return item.deviceId_.empty() || item.deviceId_ == "default"; });

                if (managed)
                    return result;
                auto db{core::data::DatabaseService::open(path)};
                if (db)
                {
                    auto scale{(*db)->load_font_scale()};
                    auto route{(*db)->load_output_device()};
                    /* en: Only a malformed route with a known revision permits an explicit reset.
                     * Never substitute the system default after a read failure.
                     * zh_CN: 仅路由损坏且修订号已知时才允许显式重置。读取失败时不得代入系统默认。 */
                    if (scale && !route && route.error().code_ == core::domain::ErrorCode::StorageFailure &&
                        route.error().messageKey_ == "settings.output")
                    {
                        result.revision_      = scale->revision_;
                        result.resetRequired_ = true;
                        return result;
                    }
                    if (scale && route)
                    {
                        result.id_       = std::move(*route);
                        result.revision_ = scale->revision_;
                        return result;
                    }
                }
                result.failed_ = true;
                return result;
            }};
        pending_   = task.get_future();
        discovery_ = std::jthread{std::move(task)};
    }
    catch (...)
    {
        rejected_ = true;
    }
}

void OutputPreferences::save(std::string id)
{
    if (busy())
        return;
    try
    {
        std::string name;
        if (!id.empty())
        {
            auto found{std::ranges::find(current_.devices_, id, &core::audio::OutputDeviceView::deviceId_)};
            if (current_.resetRequired_ || found == current_.devices_.end())
            {
                rejected_ = true;
                return;
            }
            name = found->displayName_.find_first_not_of(" \t\n\r") == std::string::npos ? id : found->displayName_;
        }
        if (!session_.owns_settings())
        {
            /* en: Failed audio startup has already closed the session workers. Reopen storage alone so a
                 * missing fixed sink can be replaced without starting playback or falling back.
                 * zh_CN: 音频启动失败后会话工作线程已退出。仅重开存储，让用户能改选缺失的固定设备，
                 * 不触发播放或自动回退。 */
            pending_ = std::async(std::launch::async,
                                  [path = session_.preferences_path(), copy = current_, id, name]() mutable {
                                      copy.failed_ = true;
                                      if (auto db{core::data::DatabaseService::open(path)})
                                          if (auto saved{(*db)->set_output_device(id, name, copy.revision_)})
                                          {
                                              copy.id_            = id;
                                              copy.revision_      = saved->revision_;
                                              copy.failed_        = false;
                                              copy.resetRequired_ = false;
                                          }
                                      return copy;
                                  });
            return;
        }
        auto reply{std::make_shared<std::promise<Snapshot>>()};
        pending_ = reply->get_future();
        if (!session_.save_output(id, name,
                                  [reply, copy = current_, id](core::application::Status status) mutable noexcept {
                                      copy.failed_ = !status;
                                      if (status)
                                      {
                                          copy.id_.swap(id);
                                          copy.resetRequired_ = false;
                                      }
                                      reply->set_value(std::move(copy));
                                  }))
            rejected_ = true;
    }
    catch (...)
    {
        rejected_ = true;
    }
}

bool OutputPreferences::poll()
{
    if (std::exchange(rejected_, false))
    {
        route_           = {};
        pending_         = {};
        current_.failed_ = true;
        return true;
    }
    if (!pending_.valid() || pending_.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
        return false;
    try
    {
        if (route_.valid() && route_.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
            return false;
        auto next{pending_.get()};
        if (route_.valid())
        {
            auto id{route_.get()};
            if (id)
                next.id_ = std::move(*id);
            else
                next.failed_ = true;
        }
        current_ = std::move(next);
    }
    catch (...)
    {
        route_           = {};
        current_.failed_ = true;
    }
    return true;
}

} /* namespace tone_ferry::ui::desktop */
