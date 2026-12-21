module;

#include <QApplication>
#include <QComboBox>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QStringListModel>
#include <QTimer>
#include <QVBoxLayout>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/collections/ListView.h>
#include <FluentQt/components/scrolling/ScrollBar.h>
#include <FluentQt/components/textfields/Label.h>

module ToneFerry.UI.Desktop.HomePage;

import std;
import ToneFerry.UI.Desktop.LocalRoutes;
import ToneFerry.UI.Desktop.ViewSupport;

namespace tone_ferry::ui::desktop::view_detail
{
namespace
{
class HomeView final : public QObject, public HomePage, private HomeHost
{
public:
    explicit HomeView(HomeHost host) : HomeHost{std::move(host)}
    {
        auto* pageLayout{new QVBoxLayout{&page_}};
        pageLayout->setContentsMargins(0, 0, 0, 0);
        auto* scroll{new QScrollArea{&page_}};
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setVerticalScrollBar(new fluent::scrolling::ScrollBar{Qt::Vertical, scroll});
        scroll->setWidgetResizable(true);
        auto* homeContent{new QWidget{scroll}};
        homeContent->setObjectName(QStringLiteral("homeContent"));
        scroll->setWidget(homeContent);
        /* en: A focused action may sit below the viewport at large font scales.
           zh_CN: 大字号下获得焦点的操作可能位于可视区域下方。 */
        connect(qApp, &QApplication::focusChanged, scroll, [scroll, homeContent](QWidget*, QWidget* focus) {
            if (focus && homeContent->isAncestorOf(focus))
                scroll->ensureWidgetVisible(focus, 0, 8);
        });
        pageLayout->addWidget(scroll);
        auto* home{new QVBoxLayout{homeContent}};
        /* en: Grow the scroll content when the queue appears instead of compressing the title and actions.
           zh_CN: 队列出现时让滚动内容增高，避免挤压标题和操作按钮。 */
        home->setSizeConstraint(QLayout::SetMinimumSize);
        home->setContentsMargins(28, 22, 28, 22);
        home->setSpacing(16);
        pageTitle_ = section_title(text("Home"), homeContent, true);
        home->addWidget(pageTitle_);
        auto* hero{card(homeContent)};
        auto* heroRow{new QHBoxLayout{hero}};
        heroRow->setContentsMargins(24, 22, 24, 22);
        auto* intro{new QVBoxLayout{}};
        intro->setSpacing(10);
        heroRow->addLayout(intro, 1);
        heroKicker_.setProperty("toneferryMuted", true);
        heroTitle_.setObjectName(QStringLiteral("homeHeroTitle"));
        heroTitle_.setFluentTypography(Typography::FontRole::TitleLarge);
        heroTitle_.setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
        heroTitle_.setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        heroDetail_.setObjectName(QStringLiteral("homeHeroDetail"));
        heroDetail_.setWordWrap(true);
        heroDetail_.setProperty("toneferryMuted", true);
        for (auto* label : std::array<QLabel*, 3>{&heroKicker_, &heroTitle_, &heroDetail_})
        {
            label->setTextFormat(Qt::PlainText);
            intro->addWidget(label);
        }
        auto* heroActions{new QHBoxLayout{}};
        heroActions->addWidget(&homeAction_);
        heroActions->addWidget(&playSample_);
        heroActions->addWidget(&open_);
        heroActions->addStretch(1);
        intro->addLayout(heroActions);
        accent_button(homeAction_);
        accent_button(playSample_);

        heroArtwork_ = new QLabel{hero};
        heroArtwork_->setPixmap(
            QPixmap{QStringLiteral(":/toneferry/assets/branding/toneferry-icon-preview.png")}.scaled(
                96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        heroArtwork_->setAlignment(Qt::AlignCenter);
        heroArtwork_->setProperty("toneferryHeroArtwork", true);
        heroArtwork_->setFixedSize(144, 144);
        heroRow->addWidget(heroArtwork_);
        home->addWidget(hero);
        homeAction_.setObjectName(QStringLiteral("homePrimaryAction"));
        homeAction_.hide();
        connect(&homeAction_, &QPushButton::clicked, this, [this] { activate_(homeMode_); });
        homeRecentLabel_.setProperty("toneferryHeadingScale", 1.3);
        homeRecent_.setModel(&homeRows_);
        homeRecent_.setEditTriggers(QAbstractItemView::NoEditTriggers);
        /* en: Recent plays are read-only. Keep Fluent hover and press feedback without a persistent selection.
           zh_CN: 最近播放只供浏览。保留 Fluent 悬停与按压反馈，不留下持久选中状态。 */
        homeRecent_.setSelectionMode(fluent::collections::SelectionMode::None);
        homeRecent_.setObjectName(QStringLiteral("homeRecentPlays"));
        homeRecent_.setAccessibleName(text("Recent plays"));
        homeRecent_.setMaximumHeight(160);
        auto* recentHeader{new QHBoxLayout{}};
        recentHeader->addWidget(&homeRecentLabel_, 1);
        recentHeader->addWidget(&viewQueue_);
        viewQueue_.setObjectName(QStringLiteral("homeViewQueue"));
        /* en: Queue navigation is independent of the hero action and never plays a history row.
           zh_CN: 查看队列独立于首页主操作，不触发历史曲目播放。 */
        connect(&viewQueue_, &QPushButton::clicked, this, [this] { activate_(HomeAction::OpenQueue); });
        home->addLayout(recentHeader);
        home->addWidget(&homeRecent_);
        homeRecentLabel_.hide();
        viewQueue_.hide();
        homeRecent_.hide();
        home->addWidget(section_title(text("Sources"), homeContent));
        auto* sourceCard{card(homeContent)};
        auto* sourceRow{new QHBoxLayout{sourceCard}};
        sourceRow->setContentsMargins(16, 12, 16, 12);
        auto* sourceCopy{new QVBoxLayout{}};
        auto* sourceTitle{
            new fluent::textfields::Label{text("Local files"), sourceCard}
        };
        sourceTitle->setFluentTypography(Typography::FontRole::BodyStrong);
        sourceTitle->setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
        sourceCopy->addWidget(sourceTitle);
        sourceState_.setProperty("toneferryMuted", true);
        sourceState_.setWordWrap(true);
        sourceCopy->addWidget(&sourceState_);
        sourceRow->addLayout(sourceCopy, 1);
        sourceRow->addWidget(&toggle_);
        home->addWidget(sourceCard);
        toggle_.setObjectName(QStringLiteral("toggleLocalProvider"));
        toggle_.setEnabled(false);
        fontScaleLabel_.setBuddy(&fontScale_);
        fontScale_.setObjectName(QStringLiteral("fontScale"));
        fontScale_.setAccessibleName(text("Font size"));
        fontScale_.setFocusPolicy(Qt::StrongFocus);
        for (int percent{100}; percent <= 200; percent += 25)
        {
            fontScale_.addItem(text("%1%").arg(percent), percent);
        }
        auto* appearance{new QHBoxLayout{}};
        appearance->addWidget(&fontScaleLabel_);
        appearance->addWidget(&fontScale_);
        appearance->addStretch(1);
        appearance->addWidget(&libraryButton_);
        home->addLayout(appearance);
        home->addWidget(&fontScaleStatus_);
        fontScaleStatus_.setObjectName(QStringLiteral("fontScaleStatus"));
        fontScaleStatus_.setWordWrap(true);
        fontScaleStatus_.setFocusPolicy(Qt::ClickFocus);
        fontScaleStatus_.hide();
        home->addStretch();
        scroll_ = scroll;
        scroll->viewport()->installEventFilter(this);
    }

    void show_recent(const HomeViewModel& model) override
    {
        QStringList titles;
        for (const auto& row : model.recent_)
            titles.append(QString::fromStdString(row.title_));
        homeRows_.setStringList(titles);
        homeRecentLabel_.setVisible(!titles.isEmpty());
        viewQueue_.setVisible(!titles.isEmpty());
        homeRecent_.setVisible(!titles.isEmpty());
    }

    void set_source(const QString& summary) override
    {
        sourceState_.setText(summary);
    }

    void render(HomeAction mode, const QString& title, std::uint32_t positionMs, bool pending) override
    {
        heroKicker_.setText(title.isNull() ? text("YOUR LOCAL MUSIC") : text("CURRENT QUEUE"));
        /* en: Keep the introduction wrappable. A filename must not push actions down by growing
           the card indefinitely. Fluent elides the visible line and retains the full text for hover.
           zh_CN: 引导语允许换行。文件名不能让卡片无限增高并挤走操作，Fluent 省略可见行并保留悬停全文。 */
        const bool startupError{mode == HomeAction::ViewSources || mode == HomeAction::ViewDevices ||
                                mode == HomeAction::ViewDiagnostics};
        const auto heading{startupError     ? text("Playback unavailable")
                           : title.isNull() ? text("Listen on your terms")
                                            : title};
        heroTitle_.setWordWrap(title.isNull());
        heroTitle_.setTextElideMode(title.isNull() ? Qt::ElideNone : Qt::ElideRight);
        heroTitle_.setAccessibleName(heading);
        heroTitle_.setText(heading);
        heroDetail_.setText(
            mode == HomeAction::ContinueSaved  ? text("Local source · Resume at %1").arg(playback_time(positionMs))
            : mode == HomeAction::OpenQueue    ? text("Your local queue is ready.")
            : mode == HomeAction::RetryDisable ? text("Could not disable local playback. Try again.")
            : mode == HomeAction::RepairSource ? text("Check the signed local source to start playing.")
            : mode == HomeAction::ViewSources
                ? text("The signed local source is unavailable. Check the installed provider package.")
            : mode == HomeAction::ViewDevices     ? text("Could not open the default output")
            : mode == HomeAction::ViewDiagnostics ? text("Check the local startup status in Diagnostics.")
            : mode == HomeAction::EnableSource
                ? text("Enable the local source to play files you choose.")
                : text("Open a FLAC file or try the bundled sample. No internet required."));

        homeAction_.setEnabled(!pending);
        /* en: Keep one accent when a queue or source action takes precedence.
           Restyle the existing sample button to preserve keyboard focus and tab order.
           zh_CN: 队列或音源操作优先时只保留一个强调按钮。沿用样例按钮以保留键盘焦点和 Tab 顺序。 */
        const bool samplePrimary{mode == HomeAction::OpenFile};
        if (mode != homeMode_)
            homeAction_.setIconGlyph(startupError                        ? Typography::Icons::Settings
                                     : mode == HomeAction::ContinueSaved ? Typography::Icons::Play
                                     : mode == HomeAction::OpenQueue     ? Typography::Icons::List
                                                                         : QString{});
        if (samplePrimary != (homeMode_ == HomeAction::OpenFile))
            accent_button(playSample_, samplePrimary);
        homeMode_ = mode;
        homeAction_.setVisible(!samplePrimary);
        switch (mode)
        {
        case HomeAction::ViewSources:
            homeAction_.setText(text("View source settings"));
            break;
        case HomeAction::ViewDevices:
            homeAction_.setText(text("View device settings"));
            break;
        case HomeAction::ViewDiagnostics:
            homeAction_.setText(text("View diagnostics"));
            break;
        case HomeAction::ContinueSaved:
            homeAction_.setText(text("Continue last playback"));
            break;
        case HomeAction::OpenQueue:
            homeAction_.setText(text("Open queue"));
            break;
        case HomeAction::EnableSource:
            homeAction_.setText(text("Enable local source"));
            break;
        case HomeAction::RetryDisable:
            homeAction_.setText(text("Retry disable"));
            break;
        case HomeAction::RepairSource:
            homeAction_.setText(text("Repair local source"));
            break;
        case HomeAction::OpenFile:
            break;
        }
    }

private:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Resize)
        {
            /* en: Measure the viewport after the persistent player has taken its share. In a short
               viewport, keep the action row above the fold by dropping duplicate branding and
               using a smaller Fluent heading role that still follows the global font scale.
               zh_CN: 按常驻播放栏布局后的实际视口判断。空间不足时收起重复的页名与品牌图，
               切换到仍跟随全局字号的 Fluent 副标题，让首屏能显示操作行。 */
            constexpr int kFullHeaderHeight{320};
            const bool    compact{static_cast<QWidget*>(watched)->height() < kFullHeaderHeight};
            if (compact != pageTitle_->isHidden())
            {
                pageTitle_->setVisible(!compact);
                heroArtwork_->setVisible(!compact);
                heroTitle_.setFluentTypography(compact ? Typography::FontRole::Subtitle
                                                       : Typography::FontRole::TitleLarge);
            }
            /* en: Reflow can move an already focused action without emitting focusChanged.
               Check the current focus after the viewport has applied its new layout.
               zh_CN: 重排可能移动已聚焦的操作而不触发焦点变化。等视口应用新布局后再检查当前焦点。 */
            QTimer::singleShot(0, scroll_, [scroll = scroll_] {
                auto* focus{QApplication::focusWidget()};
                if (focus && scroll->widget()->isAncestorOf(focus))
                    scroll->ensureWidgetVisible(focus, 0, 8);
            });
        }
        return QObject::eventFilter(watched, event);
    }

    QScrollArea*                  scroll_{};
    QLabel*                       pageTitle_{};
    QLabel*                       heroArtwork_{};
    HomeAction                    homeMode_{HomeAction::OpenFile};
    fluent::basicinput::Button    homeAction_{&page_};
    QLabel                        heroKicker_{&page_};
    fluent::textfields::Label     heroTitle_{&page_};
    QLabel                        heroDetail_{&page_};
    QLabel                        sourceState_{&page_};
    QLabel                        homeRecentLabel_{text("Recent plays"), &page_};
    fluent::basicinput::Button    viewQueue_{text("View queue"), &page_};
    QStringListModel              homeRows_;
    fluent::collections::ListView homeRecent_{&page_};
};
} /* namespace */

std::unique_ptr<HomePage> make_home_page(HomeHost host)
{
    return std::make_unique<HomeView>(std::move(host));
}

} /* namespace tone_ferry::ui::desktop::view_detail */
