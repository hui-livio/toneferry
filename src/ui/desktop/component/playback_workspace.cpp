module;

#include <QActionGroup>
#include <QApplication>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputMethodEvent>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QShortcut>
#include <QStandardItemModel>
#include <QStyleHints>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/dialogs_flyouts/Flyout.h>
#include <FluentQt/components/foundation/MotionPolicy.h>
#include <FluentQt/components/foundation/overlay/OverlayGeometry.h>
#include <FluentQt/components/layout/Divider.h>
#include <FluentQt/components/menus_toolbars/Menu.h>
#include <FluentQt/components/textfields/AutoSuggestBox.h>
#include <FluentQt/components/textfields/Label.h>
#include <FluentQt/components/windowing/TitleBar.h>
#include <FluentQt/components/windowing/Window.h>
#include <FluentQt/design/Animation.h>
#include <FluentQt/design/IconCatalog.h>

module ToneFerry.UI.Desktop.Workspace;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Application;
import ToneFerry.UI.Desktop.LocalRoutes;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.ViewSupport;

namespace tone_ferry::ui::desktop::view_detail
{
namespace
{
namespace domain  = core::domain;
using ShellButton = fluent::basicinput::Button;

class ThemeMenu final : public fluent::menus_toolbars::FluentMenu
{
public:
    ThemeMenu(const QString& title, fluent::dialogs_flyouts::Popup& popup) : FluentMenu{title, &popup}, popup_{popup}
    {
        setWindowFlags(Qt::Widget);
        setFocusPolicy(Qt::StrongFocus);
    }

private:
    fluent::dialogs_flyouts::Popup& popup_;

    void keyPressEvent(QKeyEvent* event) override
    {
        /* en: Embedded FluentMenu only clears selection on Escape. Dismiss its host and restore focus.
           zh_CN: 嵌入式 FluentMenu 按 Esc 仅清除选中项，需关闭宿主弹层并恢复焦点。 */
        if (event->key() == Qt::Key_Escape)
        {
            popup_.closeWithReason(fluent::dialogs_flyouts::Popup::Escape);
            event->accept();
            return;
        }
        FluentMenu::keyPressEvent(event);
    }

    void update_card_mask()
    {
        /* en: FluentMenu reserves the horizontal margins for its painted shadow. Clip only
           that outer area, keeping the SDK's item geometry and opaque-platform mask.
           zh_CN: FluentMenu 将水平边距留给绘制阴影。仅裁掉卡片外围，保留 SDK 的菜单项布局和不透明平台遮罩。 */
        const int inset{contentsMargins().left()};
        if (inset > 0)
            setMask(fluent::overlay::roundedRectRegion(fluent::overlay::visibleCardRect(rect(), inset),
                                                       themeRadius().overlay));
    }

    void resizeEvent(QResizeEvent* event) override
    {
        FluentMenu::resizeEvent(event);
        update_card_mask();
    }

    void showEvent(QShowEvent* event) override
    {
        FluentMenu::showEvent(event);
        /* en: The same-window Popup already accounts for the shadow inset.
           zh_CN: 同窗口 Popup 已计算阴影边距，无需菜单再次偏移。 */
        const int offset{fluent::overlay::defaultShadowMargin() - contentsMargins().left()};
        move(offset, offset);
        /* en: Fluent-Qt 1.13.5 reveals the labels beyond the partially painted card.
           Finish only this menu's entrance before the first frame, leaving global motion intact.
           zh_CN: Fluent-Qt 1.13.5 在卡片展开完成前就绘制下方文字。
           仅让本菜单的入场在首帧前完成，不修改全局动效。 */
        if (auto* reveal{findChild<QVariantAnimation*>(QStringLiteral("fluentMenuEntranceAnimation"),
                                                       Qt::FindDirectChildrenOnly)};
            reveal && reveal->state() == QAbstractAnimation::Running)
            reveal->setCurrentTime(reveal->duration());
        update_card_mask();
    }
};

class WorkspaceView final : public QObject, public Workspace, private WorkspaceHost
{
public:
    explicit WorkspaceView(WorkspaceHost host) : WorkspaceHost{std::move(host)}
    {
    }

    ~WorkspaceView() override
    {
        /* en: Navigation owns the buttons and can hide them after the marker has been destroyed.
           zh_CN: 导航栏持有按钮，可能在指示条析构后才隐藏它们。 */
        for (auto* button : {&navHome_, &navQueue_, &navFavorites_, &navSettings_, &navSourceSettings_})
            button->removeEventFilter(this);
    }

    void setup_workspace(QVBoxLayout& shell, QWidget& queue, QWidget& library, QWidget& settings) override;

    QPushButton& skin() override
    {
        return skin_;
    }

    std::array<QAction*, 4>& actions() override
    {
        return themeActions_;
    }

    void refresh_navigation() override;
    void refresh_search() override;
    void focus_search() override;

    void clear_search() override
    {
        searchField_->clear();
    }

    void resize_navigation(int width) override;

    void compact_navigation(bool stacked) override
    {
        navigation_.layout()->setContentsMargins(12, stacked ? 10 : 18, 12, stacked ? 8 : 16);
        navigation_.layout()->setSpacing(stacked ? 4 : 6);
    }

    void update_fonts() override;
    void apply_palette(const QPalette& palette) override;

    bool dark_system() const override
    {
        return systemScheme_ == Qt::ColorScheme::Dark;
    }

private:
    void setup_search();
    void position_indicator(bool animate);
    void render_transition(qreal progress);
    bool eventFilter(QObject* watched, QEvent* event) override;
    QFrame                    shellHeader_{&window_};
    fluent::textfields::Label brand_{QStringLiteral("ToneFerry"), &shellHeader_};
    QFrame                    navigation_{&workspace_};
    QPushButton&              navHome_{*make_route_button(text("Home"), &navigation_)};
    QPushButton&              navQueue_{*make_route_button(text("Queue"), &navigation_)};
    QPushButton&              navFavorites_{*make_route_button(text("Favorites"), &navigation_)};
    QPushButton&              navSettings_{*make_route_button(text("Settings"), &navigation_)};
    QPushButton&              navSourceSettings_{*make_route_button(text("Manage sources"), &navigation_)};
    QFrame                    indicator_{&navigation_};

    struct RowFill
    {
        QPushButton*            button_;
        QFrame*                 layer_;
        QGraphicsOpacityEffect* opacity_;
        qreal                   from_{};
    };

    std::vector<RowFill>    fills_;
    QGraphicsOpacityEffect* pageOpacity_{};
    QVariantAnimation       slide_{&indicator_};
    std::uint64_t           transitionRevision_{};
    QPoint                  origin_{};
    QPoint                  destination_{};
    QPushButton*            selected_{};
    ShellButton             skin_{&shellHeader_};
    std::array<QAction*, 4> themeActions_{};
    Qt::ColorScheme         systemScheme_{Qt::ColorScheme::Unknown};
    QLineEdit*              searchField_{};
    QWidget*                queueSection_{};
    QWidget*                libraryPage_{};
    QWidget*                settingsPage_{};
};

void WorkspaceView::update_fonts()
{
    for (auto* button : navigation_.findChildren<QPushButton*>())
        button->setFont(window_.font());
    /* en: Fluent scales text but keeps the default field and row heights fixed. Allow space for
       the resolved line height plus insets without reducing the normal pointer targets.
       zh_CN: Fluent 缩放文字但默认输入框和行高固定。按解析后的行高加内边距留空间，不缩小常规点击区域。 */
    auto*     search{static_cast<fluent::textfields::AutoSuggestBox*>(searchField_)};
    const int inputHeight{std::max(36, search->themeFont(search->fontRole()).lineHeight + 8)};
    search->setInputHeight(inputHeight);
    search->setMinimumWidth(std::clamp(search->minimumSizeHint().width(), 280, search->maximumWidth()));
    search->setSuggestionItemHeight(std::max(40, search->themeFont(search->suggestionFontRole()).lineHeight + 12));
    window_.titleBar()->setTitleBarHeight(std::max(56, inputHeight + 14));
}

void WorkspaceView::apply_palette(const QPalette& palette)
{
    /* en: The Fluent title bar keeps its own palette. Bind its label to the workspace WindowText
     * role explicitly. Label::Primary would install a local stylesheet on every theme change.
     * zh_CN: Fluent 标题栏有独立调色板，显式把品牌标签绑定到工作区的 WindowText。
     * Label 的 Primary 角色会在每次换肤时设置局部样式表。 */
    brand_.setPalette(palette);
    const QJsonObject field{
        {"controlDefault", palette.alternateBase().color().name()  },
        {"textTertiary",   palette.placeholderText().color().name()}
    };
    static_cast<fluent::textfields::LineEdit*>(searchField_)
        ->setThemeOverrides({
            {"light",    field},
            {"dark",     field},
            {"contrast", field}
    });
    /* en: The SDK paints catalog glyphs. Only the custom shirt outline has no matching icon.
       zh_CN: 目录图标由 SDK 绘制，仅保留没有匹配字形的衣服轮廓。 */
    const auto icon{[&](auto draw, QBrush ink) {
        QPixmap image{48, 48};
        image.fill(Qt::transparent);
        image.setDevicePixelRatio(2);
        QPainter pen{&image};
        pen.setRenderHint(QPainter::Antialiasing);
        pen.setPen(QPen{ink, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin});
        draw(pen);
        pen.end();
        return image;
    }};
    const auto secondary{palette.placeholderText()};
    const auto routeIcon{[&](const QString& glyph) {
        const auto draw{
            [&](QPainter& painter) { Typography::Icons::paintGlyph(painter, QRectF{0, 0, 24, 24}, glyph, 20); }};
        QIcon result{icon(draw, secondary)};
        result.addPixmap(icon(draw, palette.highlight()), QIcon::Normal, QIcon::On);
        return result;
    }};
    skin_.setIcon(icon(
        [](QPainter& p) {
            QPainterPath shirt;
            shirt.moveTo(8, 3);
            shirt.cubicTo(9, 8, 15, 8, 16, 3);
            for (auto point : {
                     QPoint{22, 6 },
                     {20, 11},
                     {17, 10},
                     {17, 21},
                     {7,  21},
                     {7,  10},
                     {4,  11},
                     {2,  6 }
            })
                shirt.lineTo(point);
            shirt.closeSubpath();
            p.drawPath(shirt);
        },
        secondary));
    navHome_.setIcon(routeIcon(Typography::Icons::Home));
    navQueue_.setIcon(routeIcon(Typography::Icons::List));
    navFavorites_.setIcon(routeIcon(Typography::Icons::Heart));
    navSettings_.setIcon(routeIcon(Typography::Icons::Settings));
    navSourceSettings_.setIcon(routeIcon(Typography::Icons::Folder));
    volumeIcon_.setPixmap(icon(
        [](QPainter& painter) {
            Typography::Icons::paintGlyph(painter, QRectF{0, 0, 24, 24}, Typography::Icons::Speaker, 20);
        },
        secondary));
}

class LocalSearch final : public fluent::textfields::AutoSuggestBox
{
public:
    /** en: Select the query on the UI thread unless the next IME commit could replace it.
        zh_CN: 在 UI 线程全选查询词，预编辑期间跳过以免输入法提交覆盖原文。 */
    void focus_query()
    {
        if (isInputMethodComposing())
            return;
        setFocus(Qt::ShortcutFocusReason);
        selectAll();
    }

    /** en: The parent owns this field and its model on the UI thread. Only edits change the query;
       Fluent's arrow-key preview replaces the displayed text, not the search term.
       zh_CN: 父控件在 UI 线程拥有输入框和模型。只有编辑改变查询词，Fluent 方向键预览只改变显示文字。 */
    explicit LocalSearch(QWidget* parent) : AutoSuggestBox{parent}
    {
        motion_.setObjectName(QStringLiteral("searchSuggestionMotion"));
        motion_.setStartValue(0.);
        motion_.setEndValue(1.);
        connect(&motion_, &QVariantAnimation::valueChanged, this,
                [this](const QVariant& value) { render_motion(value.toReal()); });
        connect(&motion_, &QVariantAnimation::finished, this, [this] { finish_motion(); });
        connect(&fluent::MotionPolicy::instance(), &fluent::MotionPolicy::modeChanged, this,
                [this] { finish_motion(); });
        setSuggestionModel(model_);
        auto* shortcut{
            new QShortcut{QKeySequence{Qt::CTRL | Qt::Key_K}, this}
        };
        connect(shortcut, &QShortcut::activated, this, &LocalSearch::focus_query);
        connect(this, &QLineEdit::textEdited, this, [this](const QString& value) {
            dismissed_ = false;
            query_     = value;
            preview_.clear();
        });
        connect(this, &QLineEdit::textChanged, this, [this](const QString& value) {
            if (value.isEmpty())
            {
                dismissed_ = false;
                query_.clear();
                preview_.clear();
            }
        });
        connect(this, &AutoSuggestBox::suggestionChosen, this, [this](const QVariant& key) { preview_ = key; });
        connect(this, &AutoSuggestBox::suggestionListOpenChanged, this, [this](bool open) {
            if (open)
            {
                reveal();
                return;
            }
            if (!exit_)
                finish_motion();
            /* en: Fluent consumes the first Escape in its popup filter, before keyPressEvent.
               Restore the actual input on dismissal; submission carries its own stable key.
               zh_CN: Fluent 弹层在 keyPressEvent 前消费首次 Esc。关闭时恢复用户输入，提交另带稳定键。 */
            if (preview_.isValid())
            {
                preview_.clear();
                setText(query_);
            }
            if (dismissed_)
                model_->clear();
        });
    }

    /** en: Return the unmodified user input, including whitespace and case.
       zh_CN: 返回用户原始输入，保留空白和大小写。 */
    [[nodiscard]] const QString& query() const
    {
        return query_;
    }

    /** en: Refresh the borrowed matches synchronously. Keep the highlighted model index only
       when its stable identity still exists; otherwise Enter must not activate a neighbor.
       zh_CN: 同步刷新借用的匹配项。仅当稳定标识仍存在时保留高亮索引，否则 Enter 不能激活相邻项。 */
    void present(std::span<const SearchViewModel::Match> matches)
    {
        /* en: A late queue receipt must not restore dismissed rows. Only a new edit resumes suggestions.
           zh_CN: 迟到的队列回执不得恢复已关闭的建议。仅在再次编辑后恢复建议。 */
        if (dismissed_)
            return;
        QStandardItem* retained{};
        if (preview_.isValid() && isSuggestionListOpen())
        {
            const auto found{
                std::ranges::find(matches, preview_.toString().toStdString(), &SearchViewModel::Match::key_)};
            if (found != matches.end())
            {
                const auto rows{model_->match(model_->index(0, 0), Qt::UserRole, preview_, 1, Qt::MatchExactly)};
                if (!rows.isEmpty())
                    retained = model_->itemFromIndex(rows.first());
            }
        }
        /* en: Fluent tracks its current row with a persistent index. Keep that row alive while
           replacing the rest; removing it alone would silently select its successor.
           zh_CN: Fluent 用持久索引跟踪当前行。刷新其余行时保留该行；单独删除高亮行会静默选中后继项。 */
        if (retained)
        {
            const int row{retained->row()};
            model_->removeRows(row + 1, model_->rowCount() - row - 1);
            model_->removeRows(0, row);
        }
        else
        {
            model_->clear();
            if (preview_.isValid())
            {
                preview_.clear();
                setText(query_);
            }
        }
        int row{};
        for (const auto& match : matches)
        {
            using enum SearchViewModel::Source;
            const auto source{match.source_ == Queue      ? view_detail::text("Queue")
                              : match.source_ == Favorite ? view_detail::text("Favorites")
                                                          : view_detail::text("Recent plays")};
            const auto label{view_detail::text("%1 — %2 %3")
                                 .arg(QString::fromStdString(match.title_), source, QString::number(match.position_))};
            const auto key{QString::fromStdString(match.key_)};
            if (retained && key == preview_)
            {
                retained->setText(label);
                if (text() != label)
                    setText(label);
            }
            else
            {
                auto* item{new QStandardItem{label}};
                item->setData(key, Qt::UserRole);
                model_->insertRow(row, item);
            }
            ++row;
        }
    }

private:
    using Flyout = fluent::dialogs_flyouts::Flyout;

    void render_motion(qreal progress)
    {
        if (exit_)
            exitOpacity_->setOpacity(exitStart_ * (1. - progress));
        else if (popup_ && popup_->isOpen())
        {
            popup_->setAnchorOffset(offset_ - qRound(4 * (1. - progress)));
            popup_->setPopupProgress(progress);
        }
    }

    void finish_motion()
    {
        motion_.stop();
        if (exit_)
        {
            exit_->hide();
            exit_->deleteLater();
            exit_.clear();
        }
        if (popup_)
        {
            popup_->setAnchorOffset(offset_);
            if (popup_->isOpen())
                popup_->setPopupProgress(1.);
        }
    }

    void reveal()
    {
        finish_motion();
        /* en: AutoSuggestBox owns the popup. Bind only its anchored Flyout, never a sibling menu.
           zh_CN: AutoSuggestBox 持有弹层。仅绑定锚定在本输入框的 Flyout，不影响其他菜单。 */
        for (auto* flyout : window()->findChildren<Flyout*>())
        {
            if (flyout->anchor() != this || !flyout->isOpen())
                continue;
            if (popup_ != flyout)
            {
                popup_  = flyout;
                offset_ = flyout->anchorOffset();
                connect(flyout, &Flyout::closing, this, [this, flyout](Flyout::CloseReason reason) {
                    if (flyout == popup_ && reason == Flyout::Escape)
                        dismiss();
                });
            }
            const int duration{fluent::MotionPolicy::instance().resolvedDuration(::Animation::Duration::Fast)};
            if (duration > 0)
            {
                motion_.setDuration(duration);
                motion_.setEasingCurve(::Animation::getEasing(::Animation::EasingType::Decelerate));
                render_motion(0.);
                motion_.start();
            }
            break;
        }
    }

    void dismiss()
    {
        dismissed_ = true;
        motion_.stop();
        const int duration{fluent::MotionPolicy::instance().resolvedDuration(100)};
        if (!duration)
            return;
        /* en: Fluent hides the list synchronously. Fade only an inert copy so old rows cannot receive input.
           zh_CN: Fluent 同步隐藏列表。仅淡出不可交互的副本，避免旧建议继续接收输入。 */
        exitStart_ = popup_->popupProgress();
        exit_      = new QLabel{popup_->parentWidget()};
        exit_->setObjectName(QStringLiteral("searchSuggestionExit"));
        exit_->setAttribute(Qt::WA_TransparentForMouseEvents);
        exit_->setGeometry(popup_->geometry());
        exit_->setPixmap(popup_->grab());
        exitOpacity_ = new QGraphicsOpacityEffect{exit_};
        exit_->setGraphicsEffect(exitOpacity_);
        connect(this, &QObject::destroyed, exit_, &QObject::deleteLater);
        motion_.setDuration(duration);
        motion_.setEasingCurve(::Animation::getEasing(::Animation::EasingType::Accelerate));
        render_motion(0.);
        exit_->show();
        motion_.start();
    }

    void resizeEvent(QResizeEvent* event) override
    {
        AutoSuggestBox::resizeEvent(event);
        update_placeholder();
    }

    void changeEvent(QEvent* event) override
    {
        AutoSuggestBox::changeEvent(event);
        if (event->type() == QEvent::FontChange)
            update_placeholder();
    }

    void update_placeholder()
    {
        /* en: Reserve the shortcut and query icon before choosing the hint. Never shrink the
           user's font to fit the long version in a narrow title bar.
           zh_CN: 预留快捷键与搜索图标空间后再选择提示语，窄标题栏不通过缩小用户字号来放下长文案。 */
        const auto full{view_detail::text("Search songs, artists or albums")};
        const int  available{width() - contentMargins().left() - contentMargins().right() - trailingContentWidth()};
        setPlaceholderText(fontMetrics().horizontalAdvance(full) <= available ? full
                                                                              : view_detail::text("Search music"));
    }

    void inputMethodEvent(QInputMethodEvent* event) override
    {
        /* en: Restore the query before Fluent closes its preview. Calling setText after
           preedit starts would reset the input method and discard its candidate.
           zh_CN: 在 Fluent 关闭预览前恢复查询词。预编辑开始后调用 setText 会重置输入法并丢弃候选。 */
        if (preview_.isValid() && (!event->preeditString().isEmpty() || !event->commitString().isEmpty()))
        {
            preview_.clear();
            setText(query_);
        }
        AutoSuggestBox::inputMethodEvent(event);
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier && !isInputMethodComposing() &&
            !isSuggestionListOpen())
        {
            clear();
            event->accept();
            return;
        }
        AutoSuggestBox::keyPressEvent(event);
    }

    QVariantAnimation         motion_{this};
    QPointer<Flyout>          popup_;
    QPointer<QLabel>          exit_;
    QGraphicsOpacityEffect*   exitOpacity_{};
    qreal                     exitStart_{};
    int                       offset_{};
    bool                      dismissed_{};
    QStandardItemModel* const model_{new QStandardItemModel{this}};
    QString                   query_;
    QVariant                  preview_;
};

void WorkspaceView::focus_search()
{
    static_cast<LocalSearch*>(searchField_)->focus_query();
}

void WorkspaceView::setup_search()
{
    using Search = fluent::textfields::AutoSuggestBox;
    auto* search{new LocalSearch{&shellHeader_}};
    searchField_ = search;
    search->setObjectName(QStringLiteral("desktopSearch"));
    search->setToolTip(text("Search songs, artists or albums"));
    search->setAccessibleName(text("Search local music"));
    search->setTrailingText(QStringLiteral("Ctrl+K"));
    search->setQueryButtonPlacement(Search::QueryButtonPlacement::Left);
    search->setMaximumWidth(440);
    connect(search, &QLineEdit::textEdited, this, [this] { refresh_search(); });
    connect(search, &QLineEdit::textChanged, this, [this](const QString& value) {
        if (value.isEmpty())
            refresh_search();
    });
    connect(search, &Search::querySubmitted, this, [this](const QString&, const QVariant& chosen) {
        const auto target{searchVM_.resolve(chosen.toString().toStdString(), queueVM_.rows())};
        if (!target || !queueVM_.editable())
        {
            showStatus_(text("Select an available local track to play."));
            return;
        }
        if (const auto* row{std::get_if<int>(&*target)})
        {
            if (auto result{queueVM_.play_selected(*row)})
                submitQueue_(std::move(*result));
        }
        else if (const auto* track{std::get_if<domain::TrackId>(&*target)})
            submitQueue_(queueVM_.use_favorite(*track, true));
        else
            showStatus_(text("This history entry is not in the queue or favorites. Open its local file to play."));
    });
}

void WorkspaceView::refresh_search()
{
    auto*      search{static_cast<LocalSearch*>(searchField_)};
    const auto query{search->query().trimmed()};
    if (query.isEmpty())
    {
        searchVM_.clear();
        search->present({});
        return;
    }
    search->present(searchVM_.filter(queueVM_.rows(), [&](std::string_view title) {
        return QString::fromUtf8(title).contains(query, Qt::CaseInsensitive);
    }));
}

void WorkspaceView::setup_workspace(QVBoxLayout& shell, QWidget& queue, QWidget& library, QWidget& settings)
{
    queueSection_ = &queue;
    libraryPage_  = &library;
    settingsPage_ = &settings;
    shellHeader_.setObjectName(QStringLiteral("shellHeader"));
    window_.titleBar()->setContentWidget(&shellHeader_);
    auto* header{new QGridLayout{&shellHeader_}};
    header->setContentsMargins(16, 6, 16, 6);
    header->setSpacing(0);
    const QPixmap mark{QStringLiteral(":/toneferry/assets/branding/toneferry-icon-preview.png")};
    window_.setWindowIcon(QIcon{mark});
    auto* logo{new QLabel{&shellHeader_}};
    logo->setPixmap(mark.scaled(28, 28, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    brand_.setObjectName(QStringLiteral("desktopBrand"));
    brand_.setFluentTypography(Typography::FontRole::BodyStrong);
    auto* leading{new QWidget{&shellHeader_}};
    leading->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* left{new QHBoxLayout{leading}};
    left->setContentsMargins(0, 0, 0, 0);
    left->setSpacing(10);
    left->addWidget(logo);
    left->addWidget(&brand_);
    left->addStretch();
    /* en: Span the brand across the caption counterweight, so a larger title can use the
       otherwise blank space without pushing search off center.
       zh_CN: 品牌区跨过窗口按钮的平衡列，大字号标题可占用原本的留白而不挤偏搜索框。 */
    header->addWidget(leading, 0, 0, 1, 2);
    header->setColumnStretch(0, 1);
    /* en: Give search three quarters of the balanced space up to the 440 px design width.
       Equal side weights keep it centered as the caption reservations change.
       zh_CN: 搜索框分配平衡后空间的四分之三，最大为设计稿的 440 px。
       两侧权重相同，窗口按钮预留空间变化时仍保持居中。 */
    header->setColumnStretch(2, 6);
    header->setColumnStretch(3, 1);
    const auto alignSearch{[this, header] {
        const auto inset{window_.titleBar()->systemReservedTrailingWidth() -
                         window_.titleBar()->systemReservedLeadingWidth()};
        header->setColumnMinimumWidth(1, std::max(0, inset - 8));
    }};
    connect(window_.titleBar(), &fluent::windowing::TitleBar::systemReservedTrailingWidthChanged, &shellHeader_,
            alignSearch);
    connect(window_.titleBar(), &fluent::windowing::TitleBar::systemReservedLeadingWidthChanged, &shellHeader_,
            alignSearch);
    alignSearch();
    setup_search();
    header->addWidget(searchField_, 0, 2);
    auto* trailing{new QWidget{&shellHeader_}};
    auto* right{new QHBoxLayout{trailing}};
    right->setContentsMargins(0, 0, 0, 0);
    right->addStretch();
    header->addWidget(trailing, 0, 3);
    skin_.setObjectName(QStringLiteral("desktopTheme"));
    skin_.setAccessibleName(text("Appearance theme"));
    skin_.setToolTip(skin_.accessibleName());
    skin_.setFluentStyle(ShellButton::Subtle);
    skin_.setFluentLayout(ShellButton::IconOnly);
    skin_.setIconSize({22, 22});
    skin_.setFixedSize(40, 40);
    skin_.setFocusPolicy(Qt::StrongFocus);
    right->addWidget(&skin_);
    /* en: Keep the menu on the window's backing store. A separate translucent Wayland
       popup can expose stale content when switching to the output's fractional scale.
       zh_CN: 菜单与主窗口共用绘制缓冲，避免独立透明弹窗在 Wayland 分数缩放时露出旧画面。 */
    using Popup = fluent::dialogs_flyouts::Popup;
    auto* popup{new Popup{&window_}};
    popup->setAnimationEnabled(false);
    popup->setLightDismissConsumesPress(true);
    popup->setDim(false);
    auto* menu{
        new ThemeMenu{skin_.accessibleName(), *popup}
    };
    popup->setFocusProxy(menu);
    connect(menu, &QMenu::triggered, popup, &Popup::close);
    menu->setObjectName(QStringLiteral("themeMenu"));
    auto*            group{new QActionGroup{menu}};
    const std::array names{text("System theme"), text("Light"), text("Dark"), text("High contrast")};
    for (std::size_t i{}; i < names.size(); ++i)
    {
        auto* action{menu->addAction(names[i])};
        group->addAction(action);
        action->setCheckable(true);
        action->setChecked(i == 0);
        themeActions_[i] = action;
        connect(action, &QAction::triggered, this, [this, i] { chooseTheme_(static_cast<int>(i)); });
    }
    connect(&skin_, &QPushButton::clicked, this, [this, menu, popup] {
        menu->ensurePolished();
        menu->resize(menu->sizeHint());
        const auto card{fluent::overlay::visibleCardSize(menu->size(), menu->contentsMargins().left())};
        popup->resize(fluent::overlay::outerSizeForVisibleCard(card));
        popup->setMask(fluent::overlay::roundedRectRegion(fluent::overlay::visibleCardRect(popup->rect()),
                                                          popup->themeRadius().overlay));
        popup->setPosition(&skin_, {skin_.width() - card.width(), skin_.height() + menu->themeSpacing().gap.tight});
        popup->open();
        menu->setActiveAction(themeActions_[static_cast<int>(appearance_.theme_)]);
    });
    /* en: Keep the last system signal even while an explicit theme or stage is active,
       so following the system again restores the most recently reported scheme.
       zh_CN: 固定主题或舞台期间也记录系统信号，以便恢复跟随系统时使用最新报告的配色。 */
    systemScheme_ = QApplication::styleHints()->colorScheme();
    connect(QApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this](Qt::ColorScheme scheme) {
        systemScheme_ = scheme;
        if (appearance_.theme_ == domain::AppearanceTheme::System)
            updateTheme_();
    });
    window_.titleBar()->refreshChromeExclusions();

    workspace_.setObjectName(QStringLiteral("workspaceCanvas"));
    navigation_.setObjectName(QStringLiteral("workspaceNavigation"));
    indicator_.setObjectName(QStringLiteral("routeSelectionIndicator"));
    indicator_.setFixedSize(3, 20);
    indicator_.setAttribute(Qt::WA_TransparentForMouseEvents);
    indicator_.hide();
    slide_.setObjectName(QStringLiteral("routeSelectionMotion"));
    slide_.setEasingCurve(Animation::getEasing(Animation::EasingType::Decelerate));
    slide_.setStartValue(0.0);
    slide_.setEndValue(1.0);
    connect(&slide_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant& value) { render_transition(value.toReal()); });
    /* en: Settle the layers even when the final tick brings no distinct interpolated value.
       zh_CN: 即使末帧没有产生不同的插值，也要将各层明确置于终态。 */
    connect(&slide_, &QVariantAnimation::finished, this, [this] { render_transition(1.0); });
    pageOpacity_ = new QGraphicsOpacityEffect{&pages_};
    pageOpacity_->setEnabled(false);
    pages_.setGraphicsEffect(pageOpacity_);
    connect(&fluent::MotionPolicy::instance(), &fluent::MotionPolicy::modeChanged, this,
            [this] { position_indicator(false); });
    auto* nav{new QVBoxLayout{&navigation_}};
    nav->setContentsMargins(12, 18, 12, 16);
    nav->setSpacing(6);
    const std::array links{
        std::pair{&navHome_,      &homePage_   },
        std::pair{&navQueue_,     queueSection_},
        std::pair{&navFavorites_, libraryPage_ },
        std::pair{&navSettings_,  settingsPage_}
    };
    for (const auto& [button, page] : links)
    {
        button->setProperty("toneferryRoute", true);
        button->setCheckable(true);
        /* en: Animate the fill behind the row, leaving the icon, focus ring and input target intact.
           zh_CN: 仅过渡行后方的底色层，图标、焦点框和输入目标保持不变。 */
        auto* fill{new QFrame{&navigation_}};
        fill->setObjectName(QStringLiteral("routeSelectionFill"));
        fill->setAttribute(Qt::WA_TransparentForMouseEvents);
        fill->lower();
        fill->hide();
        auto* opacity{new QGraphicsOpacityEffect{fill}};
        opacity->setOpacity(0.0);
        fill->setGraphicsEffect(opacity);
        fills_.push_back({button, fill, opacity});
        /* en: Auto-exclusive buttons share one Tab stop. Let the current route own selection
           so each visible destination remains independently reachable by keyboard.
           zh_CN: 自动互斥按钮共用一个 Tab 停靠点。由当前路由决定选中状态，让每个可见入口都能独立聚焦。 */
        button->setMinimumWidth(136);
        nav->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, button, page] {
            if (pages_.currentWidget() == page)
                button->setChecked(true);
            else
                pages_.setCurrentWidget(page);
        });
    }
    nav->addStretch(1);
    nav->addWidget(new fluent::layout::Divider{Qt::Horizontal, &navigation_});
    navSourceSettings_.setProperty("toneferryRoute", true);
    nav->addWidget(&navSourceSettings_);
    for (auto* button : navigation_.findChildren<QPushButton*>())
    {
        button->installEventFilter(this);
        button->setAccessibleName(button->text());
        button->setToolTip(button->text());
        button->setIconSize({20, 20});
    }
    QWidget::setTabOrder({&navHome_, &navQueue_, &navFavorites_, &navSettings_, &navSourceSettings_});
    connect(&navSourceSettings_, &QPushButton::clicked, this, [this] { openSettings_(1); });
    auto* body{new QHBoxLayout{&workspace_}};
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    body->addWidget(&navigation_);
    body->addWidget(&pages_, 1);
    shell.addWidget(&workspace_, 1);
    /* en: Reparenting the pages can leave the focus chain starting at a hidden control.
       Make the home route the initial keyboard target regardless of component construction order.
       zh_CN: 重新挂载页面后焦点链可能从隐藏控件开始。明确以首页路由作为初始键盘焦点，
       避免依赖组件构造顺序。 */
    navHome_.setFocus(Qt::OtherFocusReason);
}

void WorkspaceView::resize_navigation(int width)
{

    /* en: Preserve the route buttons and keyboard focus when crossing the rail breakpoint.
       zh_CN: 跨越侧栏断点时保留原路由按钮和键盘焦点。 */
    const bool compact{width < 1200};
    if (compact != navHome_.text().isEmpty())
    {
        position_indicator(false);
        navigation_.setMinimumWidth(compact ? 64 : 0);
        navigation_.setMaximumWidth(compact ? 64 : QWIDGETSIZE_MAX);
        for (auto* button : navigation_.findChildren<QPushButton*>())
        {
            button->setMinimumWidth(compact ? 0 : 136);
            button->setText(compact ? QString{} : button->accessibleName());
        }
    }
}

bool WorkspaceView::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::KeyPress)
    {
        const auto* key{static_cast<QKeyEvent*>(event)};
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
            (key->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier)
        {
            if (!key->isAutoRepeat())
                static_cast<QPushButton*>(watched)->click();
            return true;
        }
    }
    if (watched == selected_)
    {
        switch (event->type())
        {
        case QEvent::Move:
        case QEvent::Resize:
        case QEvent::FontChange:
        case QEvent::Show:
        case QEvent::Hide:
            position_indicator(false);
            break;
        default:
            break;
        }
    }
    return false;
}

void WorkspaceView::position_indicator(bool animate)
{
    /* en: Stop at the displayed position before retargeting. Old coordinates expire on reflow.
       zh_CN: 改换目标前停在当前显示位置。重排后旧坐标失效。 */
    /* en: Layout and opacity changes can synchronously retarget the indicator. A superseded
       frame must neither restart its clock nor re-enable the page effect after cancellation.
       zh_CN: 布局和透明度变化可同步触发指示条重新定位。被取代的帧不得重启时钟，
       也不得在取消后重新启用页面效果。 */
    const auto revision{++transitionRevision_};
    slide_.stop();
    pageOpacity_->setEnabled(false);
    if (!selected_ || !selected_->isVisible())
    {
        indicator_.hide();
        for (const auto& fill : fills_)
            fill.layer_->hide();
        return;
    }
    for (auto& fill : fills_)
    {
        fill.from_ = fill.opacity_->opacity();
        fill.layer_->setGeometry(fill.button_->geometry());
    }
    const auto row{selected_->geometry()};
    origin_      = indicator_.pos();
    destination_ = QPoint{row.left() + 3, row.center().y() - indicator_.rect().center().y()};
    const int duration{fluent::MotionPolicy::instance().resolvedDuration(Animation::Duration::Fast,
                                                                         animate && indicator_.isVisible())};
    if (duration == 0 || origin_ == destination_)
    {
        render_transition(1.0);
        indicator_.show();
        return;
    }
    slide_.setDuration(duration);
    render_transition(0.0);
    if (revision == transitionRevision_)
        slide_.start();
}

void WorkspaceView::render_transition(qreal progress)
{
    /* en: A single clock drives all visual changes. Navigation has already committed; no
       completion callback can activate a stale page. Keep focused content fully legible.
       zh_CN: 同一时钟驱动所有视觉变化。路由已经提交，不由结束回调激活旧页面。聚焦内容保持清晰。 */
    const auto revision{transitionRevision_};
    indicator_.move(origin_ + (destination_ - origin_) * progress);
    for (const auto& fill : fills_)
    {
        if (revision != transitionRevision_)
            return;
        const qreal opacity{std::lerp(fill.from_, fill.button_ == selected_ ? 1.0 : 0.0, progress)};
        fill.opacity_->setOpacity(opacity);
        if (revision != transitionRevision_)
            return;
        fill.layer_->setVisible(opacity > 0 && fill.button_->isVisible());
    }
    if (revision != transitionRevision_)
        return;
    pageOpacity_->setOpacity(0.8 + 0.2 * progress);
    if (revision != transitionRevision_)
        return;
    pageOpacity_->setEnabled(progress < 1.0 && appearance_.theme_ != domain::AppearanceTheme::HighContrast &&
                             !appearance_.accessibilityMode_ && !pages_.isAncestorOf(QApplication::focusWidget()));
}

void WorkspaceView::refresh_navigation()
{
    const auto* active{pages_.currentWidget()};
    /* en: The scrollable routes can shrink vertically without being held to an inactive page's minimum.
       zh_CN: 可滚动页面可以纵向缩小，不受未激活页面的最小高度约束。 */
    auto pagePolicy{pages_.sizePolicy()};
    pagePolicy.setVerticalPolicy(active == queueSection_ ? QSizePolicy::Preferred : QSizePolicy::Ignored);
    if (pagePolicy != pages_.sizePolicy())
        pages_.setSizePolicy(pagePolicy);
    navHome_.setChecked(active == &homePage_);
    navQueue_.setChecked(active == queueSection_);
    navFavorites_.setChecked(active == libraryPage_);
    navSettings_.setChecked(active == settingsPage_);
    navQueue_.setVisible(pages_.isTabVisible(pages_.indexOf(queueSection_)));
    navFavorites_.setVisible(pages_.isTabVisible(pages_.indexOf(libraryPage_)));
    /* en: Only committed page changes move the marker. Focus and data refreshes leave a running slide alone.
       zh_CN: 仅已生效的页面切换移动指示条。焦点变化和数据刷新不打断滑动。 */
    for (auto* button : {&navHome_, &navQueue_, &navFavorites_, &navSettings_})
    {
        if (button->isChecked() && selected_ != button)
        {
            selected_ = button;
            position_indicator(true);
            break;
        }
    }
}

} /* namespace */

std::unique_ptr<Workspace> make_workspace(WorkspaceHost host)
{
    return std::make_unique<WorkspaceView>(std::move(host));
}

} /* namespace tone_ferry::ui::desktop::view_detail */
