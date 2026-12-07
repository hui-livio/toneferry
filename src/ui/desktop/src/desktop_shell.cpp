module;

#include <QCloseEvent>
#include <QCoreApplication>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

module ToneFerry.UI.Desktop;

import ToneFerry.Core.Domain;

namespace tone_ferry::ui::desktop
{
namespace
{

namespace app    = core::application;
namespace domain = core::domain;
using namespace std::chrono_literals;

constexpr auto kDeliveryInterval{10ms};
constexpr auto kSelectionBudget{5s};

std::unexpected<domain::ServiceError> internal_error()
{
    return std::unexpected(
        domain::ServiceError{.code_ = domain::ErrorCode::Internal, .messageKey_ = {}, .safeDetails_ = {}});
}

QString translate(const char* text)
{
    return QCoreApplication::translate("DesktopShell", text);
}

class PlaybackPresenter
{
public:
    PlaybackPresenter(app::CompositionRoot& root, app::PlaybackCommands& commands, app::SelectLocalItem selection)
        : root_{root}, commands_{commands}, selection_{selection}
    {
    }

    void select()
    {
        const auto                     operation{domain::OperationId{domain::Uuid::random_v4()}};
        const domain::OperationContext context{.operationId_ = operation,
                                               .deadline_    = domain::SteadyTimePoint::clock::now() + kSelectionBudget,
                                               .cancellation_ = root_.work_cancellation().child(),
                                               .retryBudget_  = {}};
        auto admitted{commands_.submit(selection_, context, [this, operation](app::PlayerCommandReply reply) noexcept {
            if (reply.operation_ != operation ||
                (reply.result_ && (reply.result_->currentItem_ != selection_.item_ ||
                                   reply.result_->state_ != app::PlaybackState::Stopped)))
            {
                result_ = internal_error();
            }
            else if (!reply.result_)
            {
                result_ = std::unexpected(std::move(reply.result_.error().error_));
            }
            else
            {
                result_.emplace();
            }
        })};
        if (!admitted)
        {
            result_ = std::move(admitted);
        }
    }

    [[nodiscard]] std::optional<app::Status> take_result() noexcept
    {
        return std::exchange(result_, std::nullopt);
    }

private:
    app::CompositionRoot&      root_;
    app::PlaybackCommands&     commands_;
    app::SelectLocalItem       selection_;
    std::optional<app::Status> result_{};
};

} /* namespace */

class DesktopShell::Impl final : public QWidget
{
public:
    Impl(app::CompositionRoot& root, app::PlaybackCommands& commands, app::SelectLocalItem selection)
        : root_{root}, presenter_{root, commands, selection}
    {
        setWindowTitle(QCoreApplication::applicationName());
        resize(320, 120);
        status_.setObjectName(QStringLiteral("playbackStatus"));
        status_.setTextFormat(Qt::PlainText);
        status_.setWordWrap(true);
        close_.setText(translate("Close"));
        auto* layout{new QVBoxLayout{this}};
        layout->addWidget(&status_, 1);
        layout->addWidget(&close_, 0, Qt::AlignRight);
        connect(&close_, &QPushButton::clicked, this, &QWidget::close);
        connect(&pump_, &QTimer::timeout, this, [this] {
            if (closing_)
            {
                return;
            }
            if (std::exchange(closeRequested_, false))
            {
                close();
                return;
            }
            static_cast<void>(root_.deliver_one());
            show_result();
        });
    }

    /* 关停会交付在途结果。先关停，再析构被完成回调借用的 Presenter。 */
    ~Impl() override
    {
        static_cast<void>(shutdown());
    }

    [[nodiscard]] app::Status start(core::audio::PcmFormat format)
    {
        auto started{root_.start(format)};
        if (!started)
        {
            return started;
        }
        /* 即使冒烟选择被同步拒绝，窗口也要交付组合根接收的其他任务。 */
        pump_.start(kDeliveryInterval);
        show();
        QTimer::singleShot(0ms, this, [this] {
            if (closing_)
            {
                return;
            }
            status_.setText(translate("Checking playback…"));
            try
            {
                presenter_.select();
                show_result();
            }
            catch (...)
            {
                status_.setText(translate("Playback check failed."));
            }
        });
        return {};
    }

    [[nodiscard]] app::Status shutdown()
    {
        const bool  wasClosing{std::exchange(closing_, true)};
        app::Status stopped{};
        try
        {
            stopped = root_.shutdown();
        }
        catch (...)
        {
            stopped = internal_error();
        }
        if (root_.accepts_commands())
        {
            /* 组合根拒绝了本次关停，仍须交付它接收的任务。 */
            closing_ = wasClosing;
        }
        else
        {
            pump_.stop();
        }
        return stopped;
    }

private:
    void closeEvent(QCloseEvent* event) override
    {
        static_cast<void>(shutdown());
        if (root_.accepts_commands())
        {
            /* 保持窗口可见，由定时器在当前命令或完成回调退出后再次关窗。 */
            closeRequested_ = true;
            event->ignore();
            return;
        }
        QWidget::closeEvent(event);
    }

    void show_result()
    {
        const auto result{presenter_.take_result()};
        if (!result)
        {
            return;
        }
        if (*result)
        {
            status_.setText(translate("Playback check passed."));
        }
        else if (result->error().code_ == domain::ErrorCode::NotFound)
        {
            status_.setText(translate("Test track unavailable."));
        }
        else
        {
            status_.setText(translate("Playback check failed."));
        }
    }

    app::CompositionRoot& root_;
    PlaybackPresenter     presenter_;
    QLabel                status_{this};
    QPushButton           close_{this};
    QTimer                pump_{};
    bool                  closing_{};
    bool                  closeRequested_{};
};

DesktopShell::DesktopShell(app::CompositionRoot& root, app::PlaybackCommands& commands, app::SelectLocalItem selection)
    : impl_{std::make_unique<Impl>(root, commands, selection)}
{
}

DesktopShell::~DesktopShell() = default;

app::Status DesktopShell::start(core::audio::PcmFormat format)
{
    return impl_->start(format);
}

app::Status DesktopShell::shutdown()
{
    return impl_->shutdown();
}

} /* namespace tone_ferry::ui::desktop */
