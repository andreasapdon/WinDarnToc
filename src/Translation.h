#pragma once

// Translations for Welsh, Spanish and Japanese. The text comes from the Mac app's Localizable.strings
// (converted to Qt's %1 placeholders) plus Windows-only strings, in translations/<lang>.json,
// built into the app. Keys are the English text, as on the Mac, so a missing translation still reads correctly.

#include <QString>
#include <QStringList>

namespace Translation {
/// Languages DarnToc has: code and native name ("cy", "Cymraeg"). English first.
QList<std::pair<QString, QString>> available();
/// The saved choice ("" = follow Windows).
QString chosenLanguage();
void setChosenLanguage(const QString &code);
/// Picks the language (command line "--lang xx", then the saved choice, then Windows' display
/// languages in order) and installs the translators. Call once after QApplication exists.
QString install(const QStringList &arguments);
}
