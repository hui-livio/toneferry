#include <QAccessible>
#include <QActionGroup>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QRadioButton>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionSlider>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <FluentQt/components/layout/Card.h>
#include <FluentQt/components/menus_toolbars/Menu.h>
#include <FluentQt/components/textfields/AutoSuggestBox.h>
#include <FluentQt/components/textfields/Label.h>

#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/basicinput/ComboBox.h>
#include <FluentQt/components/basicinput/RadioButton.h>
#include <FluentQt/components/foundation/ThemeRegistry.h>
#include <FluentQt/components/windowing/TitleBar.h>
#include <FluentQt/components/windowing/Window.h>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.UI.Desktop.PlaybackViewModel;
import ToneFerry.UI.Desktop.LocalRoutes;
import ToneFerry.UI.Desktop.LocalLibraryService;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

#include "local_playback_view.hpp"

namespace tone_ferry::ui::desktop::view_detail
{
QFrame* LocalPlaybackView::card(QWidget* parent)
{
    return new fluent::layout::Card{parent};
}

QLabel* LocalPlaybackView::section_title(const QString& title, QWidget* parent, Typography::FontRole role)
{
    auto* label{
        new fluent::textfields::Label{title, parent}
    };
    label->setFluentTypography(role);
    label->setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
    return label;
}

void LocalPlaybackView::update_heading_fonts()
{
    /* en: Apply the user's scale explicitly to controls that resolve their own fonts from the active style.
       zh_CN: 对由当前样式自行解析字体的控件显式应用用户字号。 */
    for (auto* button : findChildren<ShellButton*>())
        button->setFont(font());
    for (auto* root : {static_cast<QWidget*>(&navigation_), &settingsPage_})
        for (auto* button : root->findChildren<QPushButton*>())
            if (button->property("toneferryRoute").toBool())
                button->setFont(font());
    for (auto* root : {&settingsPage_, &fullscreen_})
        for (auto* label : root->findChildren<QLabel*>())
            if (label->metaObject() == &QLabel::staticMetaObject && !label->property("toneferryHeadingScale").isValid())
                label->setFont(font());
    for (auto* combo : {&settingsFontScale_, &settingsMotion_, &lyricsSize_})
    {
        /* en: Use a standard glyph when the installed platform fonts lack the Fluent icon font.
           zh_CN: 已安装的平台字体缺少 Fluent 图标字体时，使用通用箭头字形。 */
        combo->setChevronGlyph(QStringLiteral("▾"));
        combo->setFont(font());
    }
    for (auto* button : themeChoices_->buttons())
    {
        static_cast<ThemeChoice*>(button)->setTextFont(font());
    }
    for (auto* label : findChildren<QLabel*>())
    {
        const auto scale{label->property("toneferryHeadingScale").toDouble()};
        if (scale <= 0)
            continue;
        auto heading{font()};
        heading.setBold(true);
        if (font().pixelSize() > 0)
            heading.setPixelSize(qRound(font().pixelSize() * scale));
        else if (font().pointSizeF() > 0)
            heading.setPointSizeF(font().pointSizeF() * scale);
        label->setFont(heading);
    }
    /* en: Hidden menus can receive Fluent's batched refresh too late for popup positioning.
       Resolve their roles before the very first sizeHint() and action layout at this scale.
       zh_CN: 隐藏菜单可能在弹出定位后才收到 Fluent 的批量刷新；在首次测量和排布菜单项前更新字体角色。 */
    for (auto* menu : findChildren<fluent::menus_toolbars::FluentMenu*>())
        menu->onThemeUpdated();

    /* en: Fluent scales text but keeps the default field and row heights fixed. Allow space for
       the resolved line height plus insets without reducing the normal pointer targets.
       zh_CN: Fluent 缩放文字但默认输入框和行高固定。按解析后的行高加内边距留空间，不缩小常规点击区域。 */
    auto*     search{static_cast<fluent::textfields::AutoSuggestBox*>(searchField_)};
    const int inputHeight{std::max(36, search->themeFont(search->fontRole()).lineHeight + 8)};
    search->setInputHeight(inputHeight);
    search->setMinimumWidth(std::clamp(search->minimumSizeHint().width(), 280, search->maximumWidth()));
    search->setSuggestionItemHeight(std::max(40, search->themeFont(search->suggestionFontRole()).lineHeight + 12));
    titleBar()->setTitleBarHeight(std::max(56, inputHeight + 14));
    update_stage_title();
}

void LocalPlaybackView::update_shell_icons(const QPalette& palette)
{
    /* en: Draw the prototype outlines with the theme's text color, independent of installed icon fonts.
       zh_CN: 使用主题文字色绘制原型图标轮廓，不依赖系统安装的图标字体。 */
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
    const auto routeIcon{[&](auto draw) {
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
    navHome_.setIcon(routeIcon([](QPainter& p) {
        p.drawPolygon(QPolygon{
            {3,  10},
            {12, 3 },
            {21, 10},
            {21, 21},
            {15, 21},
            {15, 14},
            {9,  14},
            {9,  21},
            {3,  21}
        });
    }));
    navQueue_.setIcon(routeIcon([](QPainter& p) {
        p.drawLine(4, 6, 20, 6);
        p.drawLine(4, 12, 20, 12);
        p.drawLine(4, 18, 12, 18);
        p.drawLine(18, 15, 18, 21);
        p.drawLine(15, 18, 21, 18);
    }));
    navFavorites_.setIcon(routeIcon([](QPainter& p) {
        QPainterPath heart{
            {12, 20}
        };
        heart.cubicTo(-6, 8, 7, 0, 12, 7);
        heart.cubicTo(17, 0, 30, 8, 12, 20);
        p.drawPath(heart);
    }));
    navSettings_.setIcon(routeIcon([&](QPainter& p) {
        p.drawLine(4, 7, 20, 7);
        p.drawLine(4, 17, 20, 17);
        p.setBrush(palette.button());
        p.drawEllipse(QPoint{9, 7}, 3, 3);
        p.drawEllipse(QPoint{15, 17}, 3, 3);
    }));
    navSourceSettings_.setIcon(routeIcon([](QPainter& p) {
        p.drawPolygon(QPolygon{
            {3,  6 },
            {9,  6 },
            {12, 9 },
            {21, 9 },
            {21, 19},
            {3,  19}
        });
    }));
    volumeIcon_.setPixmap(icon(
        [](QPainter& p) {
            p.drawPolygon(QPolygon{
                {3,  10},
                {7,  10},
                {12, 6 },
                {12, 18},
                {7,  14},
                {3,  14}
            });
            p.drawArc(10, 9, 6, 6, -45 * 16, 90 * 16);
            p.drawArc(7, 5, 14, 14, -45 * 16, 90 * 16);
        },
        secondary));
}

namespace
{
class LocalSearch final : public fluent::textfields::AutoSuggestBox
{
public:
    /** en: The parent owns this field and its model on the UI thread. Only edits change the query;
       Fluent's arrow-key preview replaces the displayed text, not the search term.
       zh_CN: 父控件在 UI 线程拥有输入框和模型。只有编辑改变查询词，Fluent 方向键预览只改变显示文字。 */
    explicit LocalSearch(QWidget* parent) : AutoSuggestBox{parent}
    {
        setSuggestionModel(model_);
        connect(this, &QLineEdit::textEdited, this, [this](const QString& value) {
            query_ = value;
            preview_.clear();
        });
        connect(this, &QLineEdit::textChanged, this, [this](const QString& value) {
            if (value.isEmpty())
            {
                query_.clear();
                preview_.clear();
            }
        });
        connect(this, &AutoSuggestBox::suggestionChosen, this, [this](const QVariant& key) { preview_ = key; });
        connect(this, &AutoSuggestBox::suggestionListOpenChanged, this, [this](bool open) {
            /* en: Fluent consumes the first Escape in its popup filter, before keyPressEvent.
               Restore the actual input on dismissal; submission carries its own stable key.
               zh_CN: Fluent 弹层在 keyPressEvent 前消费首次 Esc。关闭时恢复用户输入，提交另带稳定键。 */
            if (!open && preview_.isValid())
            {
                preview_.clear();
                setText(query_);
            }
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

    QStandardItemModel* const model_{new QStandardItemModel{this}};
    QString                   query_;
    QVariant                  preview_;
};
} /* namespace */

void LocalPlaybackView::setup_search()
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
    auto* shortcut{
        new QShortcut{QKeySequence{Qt::CTRL | Qt::Key_K}, search}
    };
    connect(shortcut, &QShortcut::activated, search, [search] {
        search->setFocus(Qt::ShortcutFocusReason);
        search->selectAll();
    });
    connect(search, &QLineEdit::textEdited, this, [this] { refresh_search(); });
    connect(search, &QLineEdit::textChanged, this, [this](const QString& value) {
        if (value.isEmpty())
            refresh_search();
    });
    connect(search, &Search::querySubmitted, this, [this](const QString&, const QVariant& chosen) {
        const auto target{searchVM_.resolve(chosen.toString().toStdString(), queueVM_.rows())};
        if (!target || !queueVM_.editable())
        {
            show_status(text("Select an available local track to play."));
            return;
        }
        if (const auto* row{std::get_if<int>(&*target)})
        {
            if (auto result{queueVM_.play_selected(*row)})
                submit_queue(std::move(*result));
        }
        else if (const auto* track{std::get_if<domain::TrackId>(&*target)})
            submit_queue(queueVM_.use_favorite(*track, true));
        else
            show_status(text("This history entry is not in the queue or favorites. Open its local file to play."));
    });
}

void LocalPlaybackView::refresh_search()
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

void LocalPlaybackView::setup_workspace(QVBoxLayout& shell)
{
    shellHeader_.setObjectName(QStringLiteral("shellHeader"));
    titleBar()->setContentWidget(&shellHeader_);
    auto* header{new QGridLayout{&shellHeader_}};
    header->setContentsMargins(16, 6, 16, 6);
    header->setSpacing(0);
    const QPixmap mark{QStringLiteral(":/toneferry/assets/branding/toneferry-icon-preview.png")};
    setWindowIcon(QIcon{mark});
    auto* logo{new QLabel{&shellHeader_}};
    logo->setPixmap(mark.scaled(28, 28, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    auto* brand{
        new fluent::textfields::Label{QStringLiteral("ToneFerry"), &shellHeader_}
    };
    brand->setObjectName(QStringLiteral("desktopBrand"));
    brand->setFluentTypography(Typography::FontRole::BodyStrong);
    auto* leading{new QWidget{&shellHeader_}};
    leading->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* left{new QHBoxLayout{leading}};
    left->setContentsMargins(0, 0, 0, 0);
    left->addWidget(logo);
    left->addWidget(brand);
    left->addStretch();
    /* en: Span the brand across the caption counterweight, so a larger title can use the
       otherwise blank space without pushing search off center.
       zh_CN: 品牌区跨过窗口按钮的平衡列，大字号标题可占用原本的留白而不挤偏搜索框。 */
    header->addWidget(leading, 0, 0, 1, 2);
    header->setColumnStretch(0, 1);
    header->setColumnStretch(2, 2);
    header->setColumnStretch(3, 1);
    const auto alignSearch{[this, header] {
        const auto inset{titleBar()->systemReservedTrailingWidth() - titleBar()->systemReservedLeadingWidth()};
        header->setColumnMinimumWidth(1, std::max(0, inset - 8));
    }};
    connect(titleBar(), &fluent::windowing::TitleBar::systemReservedTrailingWidthChanged, &shellHeader_, alignSearch);
    connect(titleBar(), &fluent::windowing::TitleBar::systemReservedLeadingWidthChanged, &shellHeader_, alignSearch);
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
    auto* menu{
        new fluent::menus_toolbars::FluentMenu{skin_.accessibleName(), &skin_}
    };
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
        connect(action, &QAction::triggered, this, [this, i] { choose_theme(static_cast<int>(i)); });
    }
    connect(&skin_, &QPushButton::clicked, this, [this, menu] {
        menu->popup(skin_.mapToGlobal(QPoint{skin_.width() - menu->sizeHint().width(), skin_.height()}));
        menu->setActiveAction(themeActions_[static_cast<int>(appearance_.theme_)]);
    });
    /* en: Keep the last system signal even while an explicit theme or stage is active,
       so following the system again restores the most recently reported scheme.
       zh_CN: 固定主题或舞台期间也记录系统信号，以便恢复跟随系统时使用最新报告的配色。 */
    systemScheme_ = QApplication::styleHints()->colorScheme();
    connect(QApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this](Qt::ColorScheme scheme) {
        systemScheme_ = scheme;
        if (appearance_.theme_ == domain::AppearanceTheme::System)
            update_theme();
    });
    titleBar()->refreshChromeExclusions();

    workspace_.setObjectName(QStringLiteral("workspaceCanvas"));
    navigation_.setObjectName(QStringLiteral("workspaceNavigation"));
    auto* nav{new QVBoxLayout{&navigation_}};
    nav->setContentsMargins(12, 18, 12, 16);
    nav->setSpacing(6);
    const std::array links{
        std::pair{&navHome_,      &homePage_    },
        std::pair{&navQueue_,     &queueSection_},
        std::pair{&navFavorites_, &libraryPage_ },
        std::pair{&navSettings_,  &settingsPage_}
    };
    for (const auto& [button, page] : links)
    {
        button->setProperty("toneferryRoute", true);
        button->setCheckable(true);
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
    auto* divider{new QFrame{&navigation_}};
    divider->setObjectName(QStringLiteral("settingsDivider"));
    divider->setFixedHeight(1);
    nav->addWidget(divider);
    navSourceSettings_.setProperty("toneferryRoute", true);
    nav->addWidget(&navSourceSettings_);
    for (auto* button : navigation_.findChildren<QPushButton*>())
    {
        button->setAccessibleName(button->text());
        button->setToolTip(button->text());
        button->setIconSize({20, 20});
    }
    QWidget::setTabOrder({&navHome_, &navQueue_, &navFavorites_, &navSettings_, &navSourceSettings_});
    connect(&navSourceSettings_, &QPushButton::clicked, this, [this] { open_settings(1); });
    auto* body{new QHBoxLayout{&workspace_}};
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    body->addWidget(&navigation_);
    body->addWidget(&pages_, 1);
    shell.addWidget(&workspace_, 1);
}

void LocalPlaybackView::arrange_player_columns()
{
    if (!playerActions_)
        return;
    constexpr std::array weights{2, 5, 3};
    const auto           margins{playerColumns_->contentsMargins()};
    const int            innerWidth{contentWidget()->width() - margins.left() - margins.right() - 2};
    const int            actionsWidth{playerActions_->sizeHint().width()};
    const int            optionsWidth{optionsBar_.isHidden() ? 0 : optionsBar_.sizeHint().width()};
    const std::array     widths{playerColumns_->itemAt(0)->widget()->sizeHint().width(),
                                playerColumns_->itemAt(1)->widget()->sizeHint().width(),
                                std::max(actionsWidth, optionsWidth)};
    const auto           extra{innerWidth - 2 * kPlayerColumnGap - std::ranges::fold_left(widths, 0, std::plus{})};
    /* en: The summary ignores its preferred width. Give a long title a full row rather than clipping
       wrapped lines in the narrow first column.
       zh_CN: 摘要忽略首选宽度；长曲名改用整行，避免在狭窄首列裁掉换行后的文字。 */
    const auto metrics{title_.fontMetrics()};
    const auto fits{[&](int width) {
        const auto bounds{metrics.boundingRect(0, 0, width, 0, Qt::TextWordWrap, trackTitle_)};
        return bounds.width() <= width && bounds.height() <= 2 * metrics.lineSpacing();
    }};
    const int  columnWidth{title_.minimumWidth() + extra * weights.front() / 10};
    const bool stacked{extra < 0 || !fits(columnWidth)};
    /* en: Before Fluent lays out its content host, the provisional width may leave no title
       space. The label cannot shrink below its minimum, even during this first measurement.
       zh_CN: Fluent 内容区首次布局前，临时宽度可能没有给标题留出空间。
       即使在这次预测量中，标题也不会缩到标签的最小宽度以下。 */
    const int  available{stacked ? title_.minimumWidth() + std::max(0, innerWidth - widths.front()) : columnWidth};
    const auto shown{stacked && !fits(available) ? metrics.elidedText(trackTitle_, Qt::ElideRight, available)
                                                 : trackTitle_};
    if (shown != title_.text())
        title_.setText(shown);
    titleEntry_.setToolTip(shown == trackTitle_ ? QString{}
                                                : QStringLiteral("<p>%1</p>").arg(trackTitle_.toHtmlEscaped()));
    const int titleHeight{std::max(24, title_.heightForWidth(available))};
    if (titleEntry_.minimumHeight() != titleHeight)
        titleEntry_.setMinimumHeight(titleHeight);
    const bool aligned{stacked && optionsWidth > 0 &&
                       innerWidth >= actionsWidth + optionsWidth + playerOptions_->spacing()};
    const auto optionsDirection{aligned ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom};
    const auto direction{stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight};
    const bool reflow{playerOptions_->direction() != optionsDirection || playerColumns_->direction() != direction};
    if (playerOptions_->direction() != optionsDirection)
        playerOptions_->setDirection(optionsDirection);
    if (playerColumns_->direction() != direction)
    {
        playerColumns_->setDirection(direction);
        playerColumns_->setSpacing(stacked ? kPlayerRowGap : kPlayerColumnGap);
        /* en: Give the taller player room by tightening only the navigation's gaps, not its hit targets.
           zh_CN: 播放栏变高时只收紧导航间距，不缩小可点击区域。 */
        navigation_.layout()->setContentsMargins(12, stacked ? 10 : 18, 12, stacked ? 8 : 16);
        navigation_.layout()->setSpacing(stacked ? 4 : 6);
    }
    /* en: Give every column its full text width before sharing unused space. Reflow the existing widgets
       instead of rebuilding them so focus, the seek gesture and the volume slider all survive a resize.
       zh_CN: 先为各列保留完整文字宽度，再分配剩余空间。只重排原控件而不重建，缩放时保留焦点、
       定位手势和内嵌音量滑块。 */
    for (std::size_t index{}; index < widths.size(); ++index)
    {
        const auto stretch{stacked ? 0 : widths[index] + extra * weights[index] / 10};
        if (playerColumns_->stretch(static_cast<int>(index)) != stretch)
            playerColumns_->setStretch(static_cast<int>(index), stretch);
    }
    if (reflow)
    {
        /* en: Propagate the new row height before the first paint at this width.
       zh_CN: 在新宽度首次绘制前将重排后的行高传给外层布局。 */
        playerColumns_->activate();
        playerLayout_->activate();
        contentWidget()->layout()->activate();
    }
}

void LocalPlaybackView::resizeEvent(QResizeEvent* event)
{
    fluent::windowing::Window::resizeEvent(event);
    /* en: Preserve the route buttons and keyboard focus when crossing the rail breakpoint.
       zh_CN: 跨越侧栏断点时保留原路由按钮和键盘焦点。 */
    const bool compact{width() < 1200};
    if (compact != navHome_.text().isEmpty())
    {
        navigation_.setMinimumWidth(compact ? 64 : 0);
        navigation_.setMaximumWidth(compact ? 64 : QWIDGETSIZE_MAX);
        for (auto* button : navigation_.findChildren<QPushButton*>())
        {
            button->setMinimumWidth(compact ? 0 : 136);
            button->setText(compact ? QString{} : button->accessibleName());
        }
    }
    arrange_player_columns();
}

void LocalPlaybackView::refresh_navigation()
{
    const auto* active{pages_.currentWidget()};
    /* en: The scrollable routes can shrink vertically without being held to an inactive page's minimum.
       zh_CN: 可滚动页面可以纵向缩小，不受未激活页面的最小高度约束。 */
    auto pagePolicy{pages_.sizePolicy()};
    pagePolicy.setVerticalPolicy(active == &queueSection_ ? QSizePolicy::Preferred : QSizePolicy::Ignored);
    if (pagePolicy != pages_.sizePolicy())
        pages_.setSizePolicy(pagePolicy);
    navHome_.setChecked(active == &homePage_);
    navQueue_.setChecked(active == &queueSection_);
    navFavorites_.setChecked(active == &libraryPage_);
    navSettings_.setChecked(active == &settingsPage_);
    navQueue_.setVisible(pages_.isTabVisible(pages_.indexOf(&queueSection_)));
    navFavorites_.setVisible(pages_.isTabVisible(pages_.indexOf(&libraryPage_)));
}

const arch::LocalPlaybackSnapshot& LocalPlaybackView::poll_snapshot(bool startup)
{
    /* en: Only the window owner drains session completions; every consumer reads the same VM projection.
     * zh_CN: 仅窗口拥有者消费会话回执，所有使用者读取同一 VM 投影。 */
    const auto previousPhase = playback_.state().snapshot_.state_;
    const auto previousItem{playback_.state().snapshot_.queue_.playbackItem_};
    auto       polled{session_.poll()};
    playback_.apply(std::move(polled), session_.plugins().local_source_state(), startup);
    const auto& snapshot{playback_.state().snapshot_};
    using enum arch::LocalPlaybackState;
    stageControls_->keep_for_status(snapshot.error_.has_value() || snapshot.state_ == Opening ||
                                    snapshot.state_ == Seeking || snapshot.state_ == Pausing ||
                                    snapshot.state_ == Resuming || snapshot.state_ == Stopping);
    refresh_queue(snapshot.queue_, previousItem != snapshot.queue_.playbackItem_);
    refresh_device_settings();
    if (pages_.currentWidget() == &settingsPage_ && settingsCategories_.currentIndex() == 3)
        refresh_diagnostics();
    if (fullscreen_.isVisible())
        refresh_fullscreen();
    render_home(homeVM_.action(session_.plugins().local_source_state(), playback_.state(), !queueVM_.rows().empty()));
    if (!startup && pages_.currentWidget() == &homePage_ && snapshot.queue_.revision_ &&
        previousPhase != snapshot.state_ &&
        (snapshot.state_ == arch::LocalPlaybackState::Playing || snapshot.state_ == arch::LocalPlaybackState::Finished))
        request_library(LoadLocalLibrary{});
    return snapshot;
}

void LocalPlaybackView::render_home(HomeAction mode)
{
    homeMode_ = mode;
    const auto id{playback_.state().snapshot_.queue_.playbackItem_};
    const auto item{std::ranges::find(queueVM_.rows(), id, &arch::LocalQueueRowView::id_)};
    heroKicker_.setText(item == queueVM_.rows().end() ? text("YOUR LOCAL MUSIC") : text("CURRENT QUEUE"));
    heroTitle_.setText(item == queueVM_.rows().end() ? text("Listen on your terms") : QString::fromUtf8(item->title_));
    heroDetail_.setText(mode == HomeAction::ContinueSaved  ? text("Your last track is ready to resume.")
                        : mode == HomeAction::OpenQueue    ? text("Your local queue is ready.")
                        : mode == HomeAction::RepairSource ? text("Check the signed local source to start playing.")
                        : mode == HomeAction::EnableSource
                            ? text("Enable the local source to play files you choose.")
                            : text("Open a FLAC file or try the bundled sample. No internet required."));
    refresh_settings_source();
    homeAction_.setEnabled(mode == HomeAction::RepairSource || !sourceRequest_);
    homeAction_.setVisible(mode != HomeAction::OpenFile);
    switch (mode)
    {
    case HomeAction::ContinueSaved:
        homeAction_.setText(text("Continue last playback"));
        break;
    case HomeAction::OpenQueue:
        homeAction_.setText(text("Open queue"));
        break;
    case HomeAction::EnableSource:
        homeAction_.setText(text("Enable local source"));
        break;
    case HomeAction::RepairSource:
        homeAction_.setText(text("Repair local source"));
        break;
    case HomeAction::OpenFile:
        break;
    }
}

void LocalPlaybackView::show_primary()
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
        arrange_player_columns();
}

void LocalPlaybackView::set_enabled(bool enabled)
{
    open_.setEnabled(enabled);
    openShortcut_.setEnabled(enabled);
    playSample_.setEnabled(enabled && !sample_.empty());
    resumeSaved_.setEnabled(enabled);
    if (!enabled)
    {
        queueSection_.setEnabled(false);
        optionsBar_.setEnabled(false);
    }
}

void LocalPlaybackView::show_time(int positionMs)
{
    time_.setText(text("%1 / %2").arg(playback_time(positionMs), playback_time(progress_.maximum())));
}

void LocalPlaybackView::park_focus()
{
    /* en: Focus the non-interactive status before disabling a control so Space cannot click a fallback button.
     * The label stays out of the Tab order; restore focus only if the user leaves it here.
     * zh_CN: 禁用控件前将焦点放到不可操作的状态标签，避免空格触发其他按钮。标签不进入 Tab 顺序；用户未移走焦点时才恢复。
     */
    status_.setFocus();
}

void LocalPlaybackView::show_status(const QString& message)
{
    status_.setText(message);
    QAccessibleAnnouncementEvent announcement{&status_, message};
    QAccessible::updateAccessibility(&announcement);
}

void LocalPlaybackView::show_restored(std::uint32_t positionMs)
{
    const auto id{playback_.state().snapshot_.queue_.playbackItem_};
    const auto row{std::ranges::find(queueVM_.rows(), id, &arch::LocalQueueRowView::id_)};
    set_playback_title(row == queueVM_.rows().end() ? text("Saved queue item") : QString::fromUtf8(row->title_));
    time_.setText(positionMs ? playback_time(positionMs) : QString{});
    show_primary();
    resumeSaved_.setVisible(positionMs != 0);
    show_status(text("Paused"));
}

void LocalPlaybackView::begin_restored(bool resumeSaved)
{
    const auto result{resumeSaved ? playback_.resume_saved() : playback_.activate()};
    if (!result)
    {
        show_status(playback_error(result.error().code_, result.error().messageKey_));
        return;
    }

    show_primary();
    time_.clear();
    returnFocus_ = &open_;
    stop_.setEnabled(true);
    stop_.setFocus();
    resumeSaved_.hide();
    pump_.start(10);
    show_status(text("Opening audio…"));
}

void LocalPlaybackView::begin(const std::filesystem::path& path, const QString& title, QPushButton& trigger,
                              std::optional<std::filesystem::path> lyrics)
{
    if (closing_)
    {
        return;
    }
    const auto lifetime{&trigger == &playSample_ ? arch::LocalFileLifetime::TemporarySample
                                                 : arch::LocalFileLifetime::UserSelection};
    auto       accepted{playback_.open_file(path, title.toUtf8().toStdString(), lifetime, std::move(lyrics))};
    if (!accepted)
    {
        show_status(playback_error(accepted.error().code_, accepted.error().messageKey_));
        return;
    }

    resumeSaved_.hide();
    show_primary();
    {
        const QSignalBlocker blocker{progress_};
        progress_.setValue(0);
        time_.clear();
    }
    progress_.setEnabled(false);
    set_playback_title(title);
    returnFocus_ = &trigger;
    stop_.setEnabled(true);
    stop_.setFocus();
    pump_.start(10);
    show_status(text("Opening audio…"));
}

} /* namespace tone_ferry::ui::desktop::view_detail */
