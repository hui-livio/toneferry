module;

#include <QComboBox>
#include <QTimer>
#include <QVBoxLayout>
#include <FluentQt/components/basicinput/ComboBox.h>
#include <FluentQt/components/textfields/Label.h>

module ToneFerry.UI.Desktop.SettingsPage:DevicePicker;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.OutputPreferences;
import ToneFerry.UI.Desktop.ViewSupport;

namespace tone_ferry::ui::desktop::view_detail
{
QString opened_output_name(const QString& reported, bool fixed)
{
    /* en: Only WSLg's Pulse endpoint warrants the default label when no name is reported.
     * Keep this display fallback out of route selection and diagnostics.
     * zh_CN: 仅使用 WSLg Pulse 端点且未报告设备名称时显示 default。
     * 显示回退不参与路由选择或诊断。 */
    const auto server{qgetenv("PULSE_SERVER")};
    const bool wslg{server == "unix:/mnt/wslg/PulseServer" || server == "/mnt/wslg/PulseServer"};
    return !reported.trimmed().isEmpty() ? reported : wslg && !fixed ? QStringLiteral("default") : text("None");
}

/* en: The UI thread owns the picker. Only refresh on category entry, never on the playback tick.
 * zh_CN: 选择器归界面线程所有。只在进入分类时刷新，避免播放计时器触发枚举。 */
class DevicePicker final : public QWidget
{
public:
    DevicePicker(QWidget* parent, const std::function<void()>& pollIdle, std::function<void()> refreshLink)
        : QWidget{parent}, refreshLink_{std::move(refreshLink)}
    {
        /* en: The playback pump stops while idle. Only sample published links while Devices is visible.
         * zh_CN: 空闲时播放轮询会停止。仅在设备页可见时读取已发布的链接，不重新枚举。 */
        connect(&linkTimer_, &QTimer::timeout, this, refreshLink_);
        auto* layout{new QVBoxLayout{this}};
        layout->setContentsMargins(0, 0, 0, 0);
        auto* label{
            new fluent::textfields::Label{text("Output on next start"), this}
        };
        label->setBuddy(&choice_);
        label->setWordWrap(true);
        layout->addWidget(label);
        choice_.setObjectName(QStringLiteral("settingsOutputDevice"));
        choice_.setAccessibleName(text("Output on next start"));
        choice_.setFocusPolicy(Qt::StrongFocus);
        choice_.setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        choice_.setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        choice_.setEnabled(false);
        layout->addWidget(&choice_);
        status_.setObjectName(QStringLiteral("settingsOutputStatus"));
        status_.setTextFormat(Qt::PlainText);
        status_.setWordWrap(true);
        status_.setFocusPolicy(Qt::ClickFocus);
        status_.setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
        layout->addWidget(&status_);
        connect(&choice_, &QComboBox::activated, this, [this](int index) {
            if (!preferences_ || preferences_->busy() || index < 0)
                return;
            /* en: Keep the committed choice visible until the write succeeds. IDs are opaque bytes.
             * zh_CN: 写入成功前保留已提交的选项。设备标识按不透明字节处理。 */
            const auto id{choice_.itemData(index).toByteArray().toStdString()};
            choice_.setCurrentIndex(committed_);
            if (index == committed_)
                return;
            preferences_->save(id);
            wait_for_result(true);
        });
        connect(&pump_, &QTimer::timeout, this, [this, &pollIdle] {
            if (saving_ && active_)
                pollIdle();
            if (preferences_ && preferences_->poll())
                finish();
        });
    }

    QString output_title(const platform::arch::LocalPlaybackSession& session, const QString& opened) const
    {
        if (auto linked{session.linked_device()})
            return text("Current output: %1").arg(QString::fromUtf8(linked->displayName_));
        return text("Opened output: %1").arg(opened);
    }

    void refresh(platform::arch::LocalPlaybackSession& session)
    {
        if (!preferences_)
            preferences_.emplace(session);
        if (preferences_->busy())
            return;
        active_ = session.opened_audio_output() != nullptr;
        preferences_->refresh();
        wait_for_result(false);
    }

    void stop()
    {
        linkTimer_.stop();
        pump_.stop();
        choice_.setEnabled(false);
        preferences_.reset();
    }

    void update_font(const QFont& font)
    {
        choice_.setChevronGlyph(QStringLiteral("▾"));
        choice_.setFont(font);
    }

private:
    void showEvent(QShowEvent* event) override
    {
        QWidget::showEvent(event);
        refreshLink_();
        linkTimer_.start(500);
    }

    void hideEvent(QHideEvent* event) override
    {
        linkTimer_.stop();
        QWidget::hideEvent(event);
    }

    void wait_for_result(bool saving)
    {
        saving_ = saving;
        status_.setText(saving ? text("Saving audio output…") : text("Checking audio devices…"));
        if (choice_.hasFocus())
            status_.setFocus();
        choice_.setEnabled(false);
        pump_.start(20);
    }

    void finish()
    {
        pump_.stop();
        choice_.clear();
        choice_.addItem(text("Follow system default"), QByteArray{});
        const auto&            selected{preferences_->selected_id()};
        std::map<QString, int> occurrences;
        for (const auto& device : preferences_->devices())
        {
            if (preferences_->reset_required() || device.deviceId_.empty())
                continue;
            auto name{QString::fromUtf8(device.displayName_).trimmed()};
            if (name.isEmpty())
                name = text("Unnamed device");
            if (const auto ordinal{++occurrences[name]}; ordinal > 1)
                name += QStringLiteral(" (%1)").arg(ordinal);
            choice_.addItem(name, QByteArray::fromStdString(device.deviceId_));
        }
        committed_ = choice_.findData(QByteArray::fromStdString(selected));
        /* en: A missing fixed device must never look like an automatic fallback to speakers.
         * zh_CN: 固定设备缺失时，不能让用户误以为已自动回退到扬声器。 */
        if (preferences_->reset_required())
        {
            committed_ = choice_.count();
            choice_.addItem(text("Invalid output setting"));
        }
        else if (committed_ < 0)
        {
            committed_ = choice_.count();
            choice_.addItem(text("Fixed device unavailable"), QByteArray::fromStdString(selected));
        }
        choice_.setCurrentIndex(committed_);
        choice_.setEnabled(choice_.count() > 1 && (saving_ || !preferences_->failed()));
        const auto message{preferences_->failed() ? saving_ ? text("Could not save audio output. Try again.")
                                                            : text("Could not load outputs. Reopen Devices to retry.")
                           : preferences_->reset_required()
                               ? text("Select Follow system default to reset the invalid output setting.")
                           : saving_              ? text("Audio output saved. Restart ToneFerry to apply.")
                           : choice_.count() == 1 ? text("Only the system default is available.")
                                                  : text("A fixed device will pause playback if disconnected.")};
        choice_.setAccessibleDescription(message);
        if (status_.hasFocus() && choice_.isEnabled())
            choice_.setFocus();
        if (isVisible() && (saving_ || preferences_->failed() || preferences_->reset_required()))
            announce_status(status_, message);
        else
            status_.setText(message);
    }

    std::function<void()>            refreshLink_;
    QTimer                           linkTimer_;
    std::optional<OutputPreferences> preferences_;
    fluent::basicinput::ComboBox     choice_{this};
    fluent::textfields::Label        status_{this};
    QTimer                           pump_;
    int                              committed_{};
    bool                             active_{};
    bool                             saving_{};
};
} /* namespace tone_ferry::ui::desktop::view_detail */
