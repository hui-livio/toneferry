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

namespace tone_ferry::ui::desktop {
namespace {

namespace app    = core::application;
namespace domain = core::domain;
using namespace std::chrono_literals;

constexpr auto kDeliveryInterval{10ms};
constexpr auto kSelectionBudget{5s};

std::unexpected<domain::ServiceError> internal_error() {
    return std::unexpected(
        domain::ServiceError{.code_ = domain::ErrorCode::Internal, .messageKey_ = {}, .safeDetails_ = {}});
}

QString translate(const char* text) { return QCoreApplication::translate("DesktopShell", text); }

class PlaybackPresenter {
public:
    PlaybackPresenter(app::CompositionRoot& root, app::PlaybackCommands& commands, app::SelectLocalItem selection)
        : root_{root}, commands_{commands}, selection_{selection} {}

    void select() {
        const auto                     operation{domain::OperationId{domain::Uuid::random_v4()}};
        const domain::OperationContext context{.operationId_ = operation,
                                               .deadline_    = domain::SteadyTimePoint::clock::now() + kSelectionBudget,
                                               .cancellation_ = root_.work_cancellation().child(),
                                               .retryBudget_  = {}};
        auto admitted{commands_.submit(selection_, context, [this, operation](app::PlayerCommandReply reply) noexcept {
            if (reply.operation_ != operation ||
                (reply.result_ && (reply.result_->currentItem_ != selection_.item_ ||
                                   reply.result_->state_ != app::PlaybackState::Stopped))) {
                result_ = internal_error();
            } else if (!reply.result_) {
                result_ = std::unexpected(std::move(reply.result_.error().error_));
            } else {
                result_.emplace();
            }
        })};
        if (!admitted) {
            result_ = std::move(admitted);
        }
    }

    [[nodiscard]] const std::optional<app::Status>& result() const noexcept { return result_; }

private:
    app::CompositionRoot&      root_;
    app::PlaybackCommands&     commands_;
    app::SelectLocalItem       selection_;
    std::optional<app::Status> result_{};
};

} /* namespace */

class DesktopShell::Impl final : public QWidget {
public:
    Impl(app::CompositionRoot& root, app::PlaybackCommands& commands, app::SelectLocalItem selection)
        : root_{root}, presenter_{root, commands, selection} {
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
            static_cast<void>(root_.deliver_one());
            show_result();
        });
    }

    ~Impl() override { static_cast<void>(shutdown()); }

    [[nodiscard]] app::Status start(core::audio::PcmFormat format) {
        auto started{root_.start(format)};
        if (!started) {
            return started;
        }
        show();
        QTimer::singleShot(0ms, this, [this] {
            if (closing_) {
                return;
            }
            status_.setText(translate("Checking playback…"));
            try {
                presenter_.select();
                if (presenter_.result()) {
                    show_result();
                } else {
                    pump_.start(kDeliveryInterval);
                }
            } catch (...) {
                status_.setText(translate("Playback check failed."));
            }
        });
        return {};
    }

    [[nodiscard]] app::Status shutdown() {
        closing_ = true;
        pump_.stop();
        try {
            return root_.shutdown();
        } catch (...) {
            return internal_error();
        }
    }

private:
    void closeEvent(QCloseEvent* event) override {
        static_cast<void>(shutdown());
        QWidget::closeEvent(event);
    }

    void show_result() {
        const auto& result{presenter_.result()};
        if (!result) {
            return;
        }
        pump_.stop();
        if (*result) {
            status_.setText(translate("Playback check passed."));
        } else if (result->error().code_ == domain::ErrorCode::NotFound) {
            status_.setText(translate("Test track unavailable."));
        } else {
            status_.setText(translate("Playback check failed."));
        }
    }

    app::CompositionRoot& root_;
    PlaybackPresenter     presenter_;
    QLabel                status_{this};
    QPushButton           close_{this};
    QTimer                pump_{};
    bool                  closing_{};
};

DesktopShell::DesktopShell(app::CompositionRoot& root, app::PlaybackCommands& commands, app::SelectLocalItem selection)
    : impl_{std::make_unique<Impl>(root, commands, selection)} {}

DesktopShell::~DesktopShell() = default;

app::Status DesktopShell::start(core::audio::PcmFormat format) { return impl_->start(format); }

app::Status DesktopShell::shutdown() { return impl_->shutdown(); }

} /* namespace tone_ferry::ui::desktop */
