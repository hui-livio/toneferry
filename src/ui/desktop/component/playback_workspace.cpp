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
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QShortcut>
#include <QStandardItemModel>
#include <QStyleHints>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/dialogs_flyouts/Flyout.h>
#include <FluentQt/components/foundation/MotionPolicy.h>
#include <FluentQt/components/layout/Divider.h>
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
import ToneFerry.UI.Desktop.RouteNavigation;

namespace tone_ferry::ui::desktop::view_detail
{
namespace
{
namespace domain  = core::domain;
using ShellButton = fluent::basicinput::Button;

class WorkspaceView final : public QObject, public Workspace, private WorkspaceHost
{
public:
    explicit WorkspaceView(WorkspaceHost host) : WorkspaceHost{std::move(host)}
    {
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

    bool search_pending() const noexcept override
    {
        return pendingSearch_ != 0;
    }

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
    void request_page(quint64 request, bool append);
    std::size_t                      pendingSearch_{};
    std::uint64_t                    editRevision_{};
    QTimer                           hints_{this};
    QFrame                           shellHeader_{&window_};
    fluent::textfields::Label        brand_{QStringLiteral("ToneFerry"), &shellHeader_};
    QFrame                           navigation_{&workspace_};
    QPushButton&                     navHome_{*make_route_button(text("Home"), &navigation_)};
    QPushButton&                     navQueue_{*make_route_button(text("Queue"), &navigation_)};
    QPushButton&                     navFavorites_{*make_route_button(text("Favorites"), &navigation_)};
    QPushButton&                     navSettings_{*make_route_button(text("Settings"), &navigation_)};
    QPushButton&                     navSourceSettings_{*make_route_button(text("Manage sources"), &navigation_)};
    std::unique_ptr<RouteNavigation> routes_{
        make_route_navigation(navigation_, std::array{&navHome_, &navQueue_, &navFavorites_, &navSettings_})};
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

    /** en: Whether Escape closed this query since the last edit or submission.
     * zh_CN: 自上次编辑或提交后，是否通过 Esc 收起了本次查询。 */
    [[nodiscard]] bool dismissed() const noexcept
    {
        return dismissed_;
    }

    /** en: Replace the suggestion model on submission, then append only to the current SDK request.
     * zh_CN: 提交时替换建议模型，之后只追加到 SDK 当前请求。 */
    void submit()
    {
        dismissed_ = false;
        preview_.clear();
        model_->clear();
        setAsyncSuggestionsEnabled(true);
        requestSuggestions();
    }

    /** en: Present owned display data only. Store the host-issued key in the existing Fluent model.
     * zh_CN: 仅展示自有显示数据，在原有 Fluent 模型保存宿主签发的键。 */
    void append_page(const platform::arch::LocalSearchPage& page)
    {
        for (const auto& row : page.rows_)
        {
            QStringList parts{QString::fromStdString(row.title_)};
            for (const auto& artist : row.artists_)
                parts.append(QString::fromStdString(artist));
            if (row.album_)
                parts.append(QString::fromStdString(*row.album_));
            const auto label{view_detail::text("%1 — %2 %3")
                                 .arg(parts.join(QStringLiteral(" · ")), view_detail::text("Local files"),
                                      QString::number(model_->rowCount() + 1))};
            auto*      item{new QStandardItem{label}};
            item->setData(QString::fromStdString(row.key_), Qt::UserRole);
            model_->appendRow(item);
        }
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
    set_tooltip(*search, text("Search songs, artists or albums"));
    search->setAccessibleName(text("Search local music"));
    search->setTrailingText(QStringLiteral("Ctrl+K"));
    search->setQueryButtonPlacement(Search::QueryButtonPlacement::Left);
    search->setMaximumWidth(440);
    search->setLoadingText(text("Searching local music…"));
    search->setLoadingMoreText(text("Loading more tracks…"));
    search->setEmptyText(text("No matching local tracks."));
    search->setEmptyDescription(text("Try another title, artist or album."));
    search->setMoreResultsText(text("More local tracks"));
    search->setRetryText(text("Retry"));
    search->setLoadMoreText(text("Load more"));
    search->setDebounceInterval(250);
    hints_.setSingleShot(true);
    connect(&hints_, &QTimer::timeout, this, [this] { refresh_search(); });
    const auto reset{[this, search] {
        ++editRevision_;
        hints_.stop();
        session_.cancel_local_search();
        search->setAsyncSuggestionsEnabled(false);
        searchVM_.clear();
        search->present({});
    }};
    connect(search, &QLineEdit::textEdited, this, [this, search, reset](const QString& value) {
        reset();
        if (!value.trimmed().isEmpty())
            hints_.start(search->debounceInterval());
    });
    connect(search, &Search::suggestionListOpenChanged, this, [this, search](bool open) {
        if (!open && search->dismissed())
        {
            ++editRevision_;
            session_.cancel_local_search();
            searchVM_.clear();
        }
    });
    connect(search, &Search::suggestionsRequested, this,
            [this](const QString&, quint64 id, bool append) { request_page(id, append); });
    connect(search, &Search::suggestionRequestCanceled, this, [this](quint64) { session_.cancel_local_search(); });
    connect(search, &QLineEdit::textChanged, this, [reset](const QString& value) {
        if (value.isEmpty())
            reset();
    });
    connect(search, &Search::querySubmitted, this, [this, search](const QString&, const QVariant& chosen) {
        if (!chosen.isValid())
        {
            if (search->query().trimmed().isEmpty())
                return;
            hints_.stop();
            /* en: Fluent closes the suggestion popup after submission. Start the new request after that
             * close and only if the user has not edited or cleared the query.
             * zh_CN: Fluent 在提交后关闭建议弹层。关闭完成后仅当用户未编辑或清空查询时启动新请求。 */
            QTimer::singleShot(0, this, [this, search, revision = ++editRevision_] {
                if (revision == editRevision_ && search->hasFocus())
                    search->submit();
            });
            return;
        }
        const auto key{chosen.toString().toStdString()};
        if (key.starts_with("s:"))
        {
            submitQueue_(session_.play_search_result(key));
            return;
        }
        const auto target{searchVM_.resolve(key, queueVM_.rows())};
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

void WorkspaceView::request_page(quint64 request, bool append)
{
    auto* search{static_cast<LocalSearch*>(searchField_)};
    auto  complete{
        [view = QPointer{this}, search, request](domain::Result<platform::arch::LocalSearchPage> page) noexcept {
            if (!view)
                return;
            --view->pendingSearch_;
            if (!search->isSuggestionRequestCurrent(request))
                return;
            if (!page)
            {
                search->failSuggestionRequest(request, page.error().code_ == domain::ErrorCode::Unsupported
                                                           ? text("This local source does not support search.")
                                                           : text("Local search is unavailable."));
                return;
            }
            search->append_page(*page);
            search->completeSuggestionRequest(request, page->more_);
        }};
    ++pendingSearch_;
    auto posted{session_.search_local(search->query().trimmed().toStdString(), append, complete)};
    if (posted)
        wakeSearch_();
    else
        complete(std::unexpected(std::move(posted.error())));
}

void WorkspaceView::refresh_search()
{
    auto* search{static_cast<LocalSearch*>(searchField_)};
    if (search->isAsyncSuggestionsEnabled() || hints_.isActive())
        return;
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
    set_tooltip(skin_, skin_.accessibleName());
    skin_.setFluentStyle(ShellButton::Subtle);
    skin_.setFluentLayout(ShellButton::IconOnly);
    skin_.setIconSize({22, 22});
    skin_.setFixedSize(40, 40);
    skin_.setFocusPolicy(Qt::StrongFocus);
    right->addWidget(&skin_);
    auto* menu{make_anchored_menu(window_, skin_,
                                  [this](QMenu&) { return themeActions_[static_cast<int>(appearance_.theme_)]; })};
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
        button->setAccessibleName(button->text());
        set_tooltip(*button, button->text());
        button->setIconSize({20, 20});
    }
    QWidget::setTabOrder({&navHome_, &navQueue_, &navFavorites_, &navSettings_, &navSourceSettings_});
    connect(&navSourceSettings_, &QPushButton::clicked, this, [this] { openSettings_(1); });
    /* en: TitleBar reserves the caption buttons outside shellHeader. Keep the divider in the
       full-width workspace so it also disappears during full-screen playback.
       zh_CN: TitleBar 在 shellHeader 外预留窗口按钮区。分隔线放在全宽工作区内，全屏播放时一并隐藏。 */
    auto* canvas{new QVBoxLayout{&workspace_}};
    canvas->setContentsMargins(0, 0, 0, 0);
    canvas->setSpacing(0);
    auto* divider{
        new fluent::layout::Divider{Qt::Horizontal, &workspace_}
    };
    divider->setObjectName(QStringLiteral("titleBarDivider"));
    canvas->addWidget(divider);
    auto* body{new QHBoxLayout};
    canvas->addLayout(body, 1);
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
        routes_->settle();
        navigation_.setMinimumWidth(compact ? 64 : 0);
        navigation_.setMaximumWidth(compact ? 64 : QWIDGETSIZE_MAX);
        for (auto* button : navigation_.findChildren<QPushButton*>())
        {
            button->setMinimumWidth(compact ? 0 : 136);
            button->setText(compact ? QString{} : button->accessibleName());
            set_frame_state(*button, "compactRoute", compact);
        }
    }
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
    if (active == &homePage_)
        routes_->select(navHome_);
    else if (active == queueSection_)
        routes_->select(navQueue_);
    else if (active == libraryPage_)
        routes_->select(navFavorites_);
    else if (active == settingsPage_)
        routes_->select(navSettings_);
    navQueue_.setVisible(pages_.isTabVisible(pages_.indexOf(queueSection_)));
    navFavorites_.setVisible(pages_.isTabVisible(pages_.indexOf(libraryPage_)));
}

} /* namespace */

std::unique_ptr<Workspace> make_workspace(WorkspaceHost host)
{
    return std::make_unique<WorkspaceView>(std::move(host));
}

} /* namespace tone_ferry::ui::desktop::view_detail */
