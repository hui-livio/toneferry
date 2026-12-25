export module ToneFerry.UI.Desktop.ViewTypes;

/* en: Share a single declaration for borrowed UI types across component modules. Complete widget
   definitions stay in implementation units so GCC need not serialize Qt's TU-local helpers.
   zh_CN: 组件模块共享借用界面类型的唯一声明。完整控件定义留在实现单元，
   避免 GCC 序列化 Qt 的翻译单元局部辅助实体。 */
export extern "C++"
{
    class QAction;
    class QBoxLayout;
    class QBrush;
    class QCheckBox;
    class QColor;
    class QComboBox;
    class QFileDialog;
    class QFont;
    class QFrame;
    class QLabel;
    class QMenu;
    class QObject;
    class QPalette;
    class QPushButton;
    class QSlider;
    class QString;
    class QStringListModel;
    class QTabWidget;
    class QTimer;
    class QVBoxLayout;
    class QWidget;

    namespace fluent::windowing
    {
    class Window;
    }

    namespace fluent::collections
    {
    class ListView;
    }

    namespace fluent::basicinput
    {
    class Button;
    }
}
