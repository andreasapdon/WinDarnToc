// DarnToc for Windows (Qt). Port of the Mac app: lossless trims of Blackmagic RAW clips.

#include "Log.h"
#include "MainWindow.h"
#include "TrimHelper.h"
#include "braw/BrawClip.h"

#include <QApplication>
#include <QFileInfo>
#include <QSysInfo>

#include <cstring>

int main(int argc, char *argv[])
{
    // "DarnToc.exe --trim-helper <source> <destination> <start> <count>": run one trim and exit.
    if (argc >= 2 && std::strcmp(argv[1], TrimHelperChild::flag) == 0) {
        QCoreApplication helperApp(argc, argv);   // for Unicode arguments
        TrimHelperChild::run(helperApp.arguments().mid(2));
    }

    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("DarnToc"));
    QApplication::setApplicationName(QStringLiteral("DarnToc"));
    QApplication::setApplicationVersion(QStringLiteral(DARNTOC_VERSION));

    Log::init();
    Log::info(QStringLiteral("DarnToc %1 starting (Qt %2, %3)")
                  .arg(QStringLiteral(DARNTOC_VERSION), QString::fromLatin1(qVersion()), QSysInfo::buildAbi()));
    BrawClip::setLogHandler([](const QString &m) { Log::info(QStringLiteral("SDK: ") + m); });

    MainWindow window;
    window.show();

    // "Open with DarnToc" / drag onto the .exe
    const QStringList args = app.arguments();
    if (args.size() >= 2 && QFileInfo::exists(args[1]))
        window.openClip(args[1]);

    return app.exec();
}
