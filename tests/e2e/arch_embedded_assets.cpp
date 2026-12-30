#include <QCryptographicHash>
#include <QDirListing>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRawFont>
#include <QResource>

#include <iostream>

namespace
{
QJsonObject read_catalog(const QString& path)
{
    return QJsonDocument::fromJson(QResource{path}.uncompressedData()).object();
}

bool check_icons(const QRawFont& font, QJsonObject& report)
{
    const auto catalog{read_catalog(QStringLiteral(":/res/icons/FluentQtIcons.json"))};
    const auto aliases{read_catalog(QStringLiteral(":/res/icons/FluentQtIconAliases.json"))};
    if (catalog.isEmpty() || aliases.isEmpty())
    {
        return false;
    }
    /* en: Resolve aliases through the catalog and check the embedded face without system fallback.
       zh_CN: 通过目录解析别名，仅检查内嵌字体，避免系统回退字体掩盖缺字。 */
    for (const auto& value : aliases)
    {
        if (!catalog.contains(value.toString()))
        {
            return false;
        }
    }
    for (const auto& value : catalog)
    {
        const auto codepoint{value.toInt(-1)};
        if (codepoint <= 0 || codepoint > 0x10ffff || !font.supportsCharacter(static_cast<uint>(codepoint)))
        {
            return false;
        }
    }
    report.insert("catalog_entries", catalog.size());
    report.insert("aliases", aliases.size());
    return true;
}
} /* namespace */

int main(int argc, char** argv)
{
    const QGuiApplication app{argc, argv};
    QJsonObject           report;
    using Flag = QDirListing::IteratorFlag;
    /* en: Only inspect the two linked resource roots. Qt itself registers unrelated resources.
       zh_CN: 只检查两个链接进来的资源根目录，排除 Qt 自身注册的无关资源。 */
    for (const auto& root : {QStringLiteral(":/res"), QStringLiteral(":/toneferry")})
    {
        for (const auto& entry : QDirListing{root, Flag::Recursive | Flag::FilesOnly})
        {
            const auto path{entry.filePath()};
            const auto data{QResource{path}.uncompressedData()};
            if (data.isEmpty())
            {
                std::cerr << "Unreadable resource " << path.toStdString() << '\n';
                return 1;
            }
            const auto  digest{QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex()};
            QJsonObject item{
                {"sha256", QString::fromLatin1(digest)},
                {"bytes",  data.size()                }
            };
            if (path.endsWith(".ttf"))
            {
                const QRawFont font{data, 16};
                if (!font.isValid() || (path == ":/res/icons/FluentQtIcons.ttf" && !check_icons(font, item)))
                {
                    std::cerr << "Invalid font or icon mapping " << path.toStdString() << '\n';
                    return 1;
                }
                item.insert("family", font.familyName());
                item.insert("style", font.styleName());
            }
            report.insert(path, item);
        }
    }
    std::cout << QJsonDocument{report}.toJson().toStdString();
}
