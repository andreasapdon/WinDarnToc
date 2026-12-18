#include "Translation.h"

#include <QCoreApplication>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibraryInfo>
#include <QLocale>
#include <QSettings>
#include <QTranslator>

namespace {

/// Looks a string up by its English text, whatever the Qt context.
class StringsTranslator : public QTranslator
{
public:
    bool load(const QString &resource)
    {
        QFile file(resource);
        if (!file.open(QIODevice::ReadOnly))
            return false;
        const QJsonObject map = QJsonDocument::fromJson(file.readAll()).object();
        for (auto it = map.constBegin(); it != map.constEnd(); ++it)
            m_strings.insert(it.key(), it.value().toString());
        return !m_strings.isEmpty();
    }

    QString translate(const char *, const char *sourceText, const char *, int) const override
    {
        if (sourceText == nullptr)
            return {};
        return m_strings.value(QString::fromUtf8(sourceText));
    }

    bool isEmpty() const override { return m_strings.isEmpty(); }

private:
    QHash<QString, QString> m_strings;
};

const char *kSettingKey = "language";

} // namespace

namespace Translation {

QList<std::pair<QString, QString>> available()
{
    return {{QStringLiteral("en"), QStringLiteral("English")},
            {QStringLiteral("cy"), QStringLiteral("Cymraeg")},
            {QStringLiteral("es"), QStringLiteral("Español")},
            {QStringLiteral("ja"), QStringLiteral("日本語")}};
}

QString chosenLanguage() { return QSettings().value(QLatin1String(kSettingKey)).toString(); }
void setChosenLanguage(const QString &code) { QSettings().setValue(QLatin1String(kSettingKey), code); }

QString install(const QStringList &arguments)
{
    const auto supported = [](const QString &code) {
        for (const auto &[c, name] : available())
            if (c == code)
                return true;
        return false;
    };

    QString language;
    const int flag = arguments.indexOf(QStringLiteral("--lang"));
    if (flag >= 0 && flag + 1 < arguments.size() && supported(arguments[flag + 1]))
        language = arguments[flag + 1];
    if (language.isEmpty() && supported(chosenLanguage()))
        language = chosenLanguage();
    if (language.isEmpty()) {
        // Windows' display languages in preference order; the first one DarnToc has wins.
        for (const QString &ui : QLocale::system().uiLanguages()) {
            const QString code = ui.section(QLatin1Char('-'), 0, 0).toLower();
            if (supported(code)) {
                language = code;
                break;
            }
        }
    }
    if (language.isEmpty())
        language = QStringLiteral("en");

    QLocale::setDefault(QLocale(language));
    if (language == QLatin1String("en"))
        return language;

    // Qt's own texts (standard buttons, dialogs) where Qt ships a translation (Spanish, Japanese).
    // Next to DarnToc.exe when installed (windeployqt puts them there), or in Qt itself when developing.
    auto *qt = new QTranslator(qApp);
    const QStringList folders{QCoreApplication::applicationDirPath() + QStringLiteral("/translations"),
                              QLibraryInfo::path(QLibraryInfo::TranslationsPath)};
    bool loaded = false;
    for (const QString &folder : folders)
        if (!loaded && qt->load(QLocale(language), QStringLiteral("qtbase"), QStringLiteral("_"), folder))
            loaded = true;
    if (loaded)
        QCoreApplication::installTranslator(qt);
    else
        delete qt;

    // Ours last, so it's asked first.
    auto *strings = new StringsTranslator();
    strings->setParent(qApp);
    if (strings->load(QStringLiteral(":/translations/%1.json").arg(language)))
        QCoreApplication::installTranslator(strings);
    return language;
}

} // namespace Translation
