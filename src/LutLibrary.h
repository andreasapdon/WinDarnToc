#pragma once

// The user's own LUTs: .cube files copied into DarnToc's data folder. A LUT is known by its file name
// without the extension. Also remembers which look was chosen for each kind of footage.
// Port of the Mac LUTLibrary. GUI thread only.

#include "LutCube.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <memory>
#include <optional>
#include <utility>

/// What the preview shows log footage through.
struct LookChoice
{
    enum class Kind { ClipLut,   // the LUT the clip carries
                      Rec709,    // the SDK's own Rec.709 conversion
                      User };    // one of the user's LUTs
    Kind kind = Kind::Rec709;
    QString name;                // User only

    static LookChoice user(const QString &name) { return {Kind::User, name}; }
    bool operator==(const LookChoice &o) const { return kind == o.kind && name == o.name; }
    bool operator!=(const LookChoice &o) const { return !(*this == o); }

    QString stored() const;
    static std::optional<LookChoice> fromStored(const QString &text);
};

class LutLibrary
{
public:
    LutLibrary();

    const QStringList &names() const { return m_names; }
    std::shared_ptr<const LutCube> cube(const QString &name, QString *error);

    /// Copies a .cube file in, once it's known to be readable, and returns its name here. Adding the same
    /// file again gives the name it already has; a different file with a name already used gets a number.
    QString add(const QString &path, QString *error);
    /// Moves DarnToc's copy to the Recycle Bin. The file it was added from isn't touched.
    bool remove(const QString &name, QString *error);

    enum class Slot { Current, Previous };   // Previous: what the C key flips back to
    static std::optional<LookChoice> choice(Slot slot, const QString &footage);
    static void remember(const LookChoice &choice, Slot slot, const QString &footage);

private:
    void refresh();
    QString file(const QString &name) const;

    QString m_folder;
    QStringList m_names;
    /// The last two LUTs read, so flipping between them doesn't read the files again.
    QList<std::pair<QString, std::shared_ptr<const LutCube>>> m_loaded;
};
