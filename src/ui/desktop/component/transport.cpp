module;

#include <QFileDialog>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>

module ToneFerry.UI.Desktop.Transport;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.PlaybackViewModel;
import ToneFerry.UI.Desktop.ViewSupport;

namespace tone_ferry::ui::desktop::view_detail
{
namespace arch   = platform::arch;
namespace app    = core::application;
namespace domain = core::domain;

void Transport::bind(QObject& context)
{
    QObject::connect(&toggle_, &QPushButton::clicked, &context, [this] {
        const bool enable{!retryDisable_ && session_.plugins().local_source_state() != app::PluginViewState::Enabled};
        if (!session_.plugins().set_local_source_enabled(enable))
        {
            showStatus_(text("The local source could not change state. Try again."));
            return;
        }
        sourceRequest_ = enable;
        setEnabled_(false);
        if (toggle_.hasFocus())
            parkFocus_();
        toggle_.setEnabled(false);
        refreshSource_();
        picker_.reject();
        pause_.setEnabled(false);
        stop_.setEnabled(false);
        progress_.setEnabled(false);
        showStatus_(enable ? text("Verifying and enabling the local source…") : text("Disabling the local source…"));
        pump_.start(10);
    });

    QObject::connect(&pause_, &QPushButton::clicked, &context, [this] {
        if (playback_.state().primary_ == PlaybackAction::PlayFromStart)
        {
            begin_restored(false);
            return;
        }
        if (playback_.state().primary_ == PlaybackAction::PlayQueue)
        {
            submitQueue_(playback_.activate());
            return;
        }
        const bool continuing{playback_.state().primary_ == PlaybackAction::Continue};
        const auto result{playback_.activate()};
        if (result)
        {
            pause_.setEnabled(false);
            pump_.start(10);
            showStatus_(continuing ? text("Resuming…") : text("Pausing…"));
        }
        else
            showStatus_(playback_error(result.error().code_, result.error().messageKey_));
    });
    QObject::connect(&stop_, &QPushButton::clicked, &context, [this] {
        if (const auto stopped{playback_.stop()}; stopped)
        {
            const auto* focus{window_.focusWidget()};
            if (focus == &stop_ || focus == &pause_ || focus == &open_ || focus == &playSample_ || focus == &progress_)
            {
                parkFocus_();
            }
            stop_.setEnabled(false);
            pause_.setEnabled(false);
            setEnabled_(false);
            pump_.start(10);
            showStatus_(text("Stopping playback…"));
        }
    });
}

void Transport::show_primary()
{
    const auto action{playback_.state().primary_};
    const auto previous{pause_.text()};
    switch (action)
    {
    case PlaybackAction::Pause:
        pause_.setText(text("Pause"));
        break;
    case PlaybackAction::Continue:
        pause_.setText(text("Continue"));
        break;
    case PlaybackAction::PlayQueue:
        pause_.setText(text("Play"));
        break;
    case PlaybackAction::PlayFromStart:
        pause_.setText(text("Play from start"));
        break;
    case PlaybackAction::None:
        break;
    }
    pause_.setEnabled(action != PlaybackAction::None);
    if (pause_.text() != previous)
    {
        pause_.setAccessibleName(pause_.text());
        set_tooltip(pause_, pause_.text());
        playback_icon(pause_, action == PlaybackAction::Pause ? "pause" : "play");
        arrangePlayer_();
    }
}

void Transport::begin_restored(bool resumeSaved)
{
    const auto result{resumeSaved ? playback_.resume_saved() : playback_.activate()};
    if (!result)
    {
        showStatus_(playback_error(result.error().code_, result.error().messageKey_));
        return;
    }

    show_primary();
    time_.clear();
    duration_.clear();
    returnFocus_ = &open_;
    stop_.setEnabled(true);
    stop_.setFocus();
    resumeSaved_.hide();
    pump_.start(10);
    showStatus_(text("Opening audio…"));
}

void Transport::begin(const std::filesystem::path& path, const QString& title, QPushButton& trigger,
                      std::optional<std::filesystem::path> lyrics, std::vector<std::filesystem::path> following)
{
    if (closing_)
    {
        return;
    }
    const auto lifetime{&trigger == &playSample_ ? arch::LocalFileLifetime::TemporarySample
                                                 : arch::LocalFileLifetime::UserSelection};
    auto       accepted{
        playback_.open_file(path, title.toUtf8().toStdString(), lifetime, std::move(lyrics), std::move(following))};
    if (!accepted)
    {
        showStatus_(playback_error(accepted.error().code_, accepted.error().messageKey_));
        return;
    }

    resumeSaved_.hide();
    show_primary();
    {
        const QSignalBlocker blocker{progress_};
        progress_.setValue(0);
        time_.clear();
        duration_.clear();
    }
    progress_.setEnabled(false);
    setTitle_(title);
    returnFocus_ = &trigger;
    stop_.setEnabled(true);
    stop_.setFocus();
    pump_.start(10);
    showStatus_(text("Opening audio…"));
}

void Transport::on_tick()
{
    const auto  previousPhase{playback_.state().snapshot_.state_};
    const auto  previousAction{playback_.state().primary_};
    const auto& snapshot{pollSnapshot_()};
    if (playback_.state().primary_ != PlaybackAction::PlayFromStart)
        resumeSaved_.hide();
    const bool changed{previousPhase != snapshot.state_ || previousAction != playback_.state().primary_};
    if (sourceRequest_.has_value())
    {
        using enum app::PluginViewState;
        const auto source{session_.plugins().local_source_state()};
        if (source == Disabling || source == Enabling)
            return;
        retryDisable_ = source == Unavailable && !*sourceRequest_;
        sourceRequest_.reset();
        /* en: A source transition can settle before the independent database edit; keep delivering its receipt.
         * zh_CN: 音源切换可能早于独立的数据库编辑完成；须继续轮询以交付编辑回执。 */
        if (!snapshot.queue_.pending_ && playback_.state().lyrics_.phase_ != LyricsPhase::Loading &&
            !playback_.lyrics_offset_pending())
            pump_.stop();
        setTitle_({});
        progress_.setValue(0);
        time_.clear();
        duration_.clear();
        toggle_.setText(retryDisable_       ? text("Retry disable")
                        : source == Enabled ? text("Disable local source")
                                            : text("Enable local source"));
        toggle_.setEnabled(true);
        refreshSource_();
        if (toggle_.isVisible() && status_.hasFocus())
            toggle_.setFocus();
        const bool outputClosed{snapshot.state_ == arch::LocalPlaybackState::OutputClosed};
        setEnabled_(source == Enabled && !outputClosed);
        QString message;
        if (retryDisable_)
        {
            message = text("Disabling the local source failed. Retry disabling it.");
        }
        else if (source == Disabled)
        {
            message = outputClosed ? text("Local source disabled.")
                                   : text("Local source disabled. Enable it to read files you choose or play "
                                          "the bundled sample.");
        }
        else if (source != Enabled)
        {
            message = text("Local source unavailable. Check the signed provider package, then enable it to "
                           "read selected files.");
        }
        else if (!outputClosed)
        {
            message = sample_.empty() ? text("Local source enabled. Open a FLAC file.")
                                      : text("Local source enabled. Choose a file or play the bundled sample.");
        }
        if (outputClosed)
        {
            if (!message.isEmpty())
            {
                message += QLatin1Char{' '};
            }
            message += playback_error(domain::ErrorCode::AudioDeviceUnavailable);
        }
        if (playback_.state().primary_ == PlaybackAction::PlayFromStart && source == Enabled &&
            snapshot.state_ == arch::LocalPlaybackState::Paused)
            showRestored_(snapshot.positionMs_);
        else
        {
            show_primary();
            showStatus_(message);
        }
        return;
    }
    const auto* focusBeforeUpdate{window_.focusWidget()};
    if (snapshot.state_ == arch::LocalPlaybackState::Idle)
    {
        progress_.setEnabled(false);
        show_primary();
        stop_.setEnabled(false);
        if (!snapshot.queue_.pending_ && playback_.state().lyrics_.phase_ != LyricsPhase::Loading &&
            !playback_.lyrics_offset_pending())
            pump_.stop();
        return;
    }
    if (snapshot.state_ == arch::LocalPlaybackState::Paused)
        stop_.setEnabled(snapshot.queue_.canStop_);
    if (snapshot.state_ == arch::LocalPlaybackState::Seeking && changed && status_.text() != text("Seeking…"))
        showStatus_(text("Seeking…"));
    show_primary();
    const bool canSeek{playback_.state().canSeek_};
    /* en: Change availability on poll, outside input handlers, so Qt can finish the gesture before focus moves.
     * zh_CN: 在轮询中而非输入回调内改变可用状态，让 Qt 在焦点移动前完成手势处理。
     */
    if (!canSeek && focusBeforeUpdate == &progress_)
    {
        parkFocus_();
    }
    progress_.setEnabled(canSeek);
    if (canSeek && window_.focusWidget() == &status_)
    {
        progress_.setFocus();
    }
    if (canSeek && !progress_.isSliderDown())
    {
        const QSignalBlocker blocker{progress_};
        progress_.setRange(
            0, static_cast<int>(std::min<std::uint32_t>(snapshot.durationMs_, std::numeric_limits<int>::max())));
        progress_.setValue(static_cast<int>(std::min<std::uint32_t>(snapshot.positionMs_, progress_.maximum())));
        showTime_(progress_.value());
    }
    /* en: Resume can return to preparation before PCM is accepted; offer Pause without announcing Playing.
     * zh_CN: 继续后可能仍在等待首帧；此时恢复暂停按钮，不提前报告正在播放。
     */
    const bool playing{snapshot.state_ == arch::LocalPlaybackState::Playing};
    if (playing || snapshot.state_ == arch::LocalPlaybackState::Opening)
    {
        stop_.setEnabled(true);
        /* en: A replacement can reach Playing between polls without an observed Opening phase.
         * zh_CN: 换曲可能在两次轮询之间已起播，未必能观察到 Opening 阶段。 */
        if (changed || (playing && status_.text() == text("Opening audio…")))
            showStatus_(playing ? text("Playing") : text("Opening audio…"));
    }
    else if (snapshot.state_ == arch::LocalPlaybackState::Paused &&
             playback_.state().primary_ == PlaybackAction::Continue)
    {
        if (changed)
            showStatus_(text("Paused"));
    }
    else if (snapshot.state_ == arch::LocalPlaybackState::Finished ||
             snapshot.state_ == arch::LocalPlaybackState::Failed ||
             snapshot.state_ == arch::LocalPlaybackState::Stopped ||
             snapshot.state_ == arch::LocalPlaybackState::OutputClosed)
    {
        if (snapshot.state_ == arch::LocalPlaybackState::Finished && !time_.text().isEmpty())
        {
            const QSignalBlocker blocker{progress_};
            progress_.setValue(progress_.maximum());
            showTime_(progress_.maximum());
        }
        if (!snapshot.queue_.pending_ && playback_.state().lyrics_.phase_ != LyricsPhase::Loading &&
            !playback_.lyrics_offset_pending())
            pump_.stop();
        stop_.setEnabled(false);
        const bool canOpen{snapshot.state_ != arch::LocalPlaybackState::OutputClosed &&
                           session_.plugins().local_source_state() == app::PluginViewState::Enabled};
        const bool retryFromStart{playback_.state().primary_ == PlaybackAction::PlayFromStart};
        /* en: Preserve a usable keyboard target; only restore the launch button if focus was lost.
         * zh_CN: 保留仍可操作的键盘焦点；仅在原焦点失效时恢复到启动按钮。
         */
        const bool restoreFocus{!focusBeforeUpdate || !focusBeforeUpdate->isEnabled() || focusBeforeUpdate == &status_};
        setEnabled_(canOpen);
        if (canOpen && restoreFocus)
        {
            const bool reselect{snapshot.error_ && needs_file_reselection(*snapshot.error_, snapshot.messageKey_)};
            (reselect || !returnFocus_ ? &open_ : retryFromStart ? &pause_ : returnFocus_)->setFocus();
        }
        showStatus_(snapshot.error_ ? playback_error(*snapshot.error_, snapshot.messageKey_, retryFromStart)
                    : snapshot.state_ == arch::LocalPlaybackState::Stopped ? text("Playback stopped.")
                                                                           : text("Playback finished."));
    }
}

} /* namespace tone_ferry::ui::desktop::view_detail */
