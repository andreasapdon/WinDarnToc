// DarnToc for Windows (Qt). Port of the Mac app: lossless trims of Blackmagic RAW clips.

#include "Diagnostics.h"
#include "Log.h"
#include "Translation.h"
#include "MainWindow.h"
#include "TrimHelper.h"
#include "braw/BrawClip.h"

#include <QApplication>
#include <QFileInfo>
#include <QIcon>
#include <QSysInfo>
#include <QTimer>

#include <cstring>

int main(int argc, char *argv[])
{
    // "DarnToc.exe --trim-helper <source> <destination> <start> <count>": run one trim and exit.
    if (argc >= 2 && std::strcmp(argv[1], TrimHelperChild::flag) == 0) {
        QCoreApplication helperApp(argc, argv);   // for Unicode arguments
        QCoreApplication::setOrganizationName(QStringLiteral("DarnToc"));
        QCoreApplication::setApplicationName(QStringLiteral("DarnToc"));
        Translation::install({});   // what goes wrong is shown to the user
        TrimHelperChild::run(helperApp.arguments().mid(2));
    }

    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("DarnToc"));
    QApplication::setApplicationName(QStringLiteral("DarnToc"));
    QApplication::setApplicationVersion(QStringLiteral(DARNTOC_VERSION));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/resources/DarnToc.png")));

    Log::init();
    const QString language = Translation::install(app.arguments());
    BrawClip::setLogHandler([](const QString &m) { Log::info(QStringLiteral("SDK: ") + m); });
    Diagnostics::start();
    Log::info(QStringLiteral("Language: %1").arg(language));
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [] { Diagnostics::endSession(); });

    MainWindow window;
    window.show();
    // Give the window a moment to appear before asking about the last session.
    QTimer::singleShot(1000, &window, [&window] { ErrorReport::offerAfterAbnormalExit(&window); });

    // "Open with DarnToc" / drag onto the .exe
    const QStringList args = app.arguments();
    if (args.size() >= 2 && !args[1].startsWith(QLatin1String("--")) && QFileInfo::exists(args[1]))
        window.openClip(args[1]);

    return app.exec();
}
