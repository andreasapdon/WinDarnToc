#include "HelpWindow.h"

#include <QApplication>
#include <QKeyEvent>
#include <QPointer>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace {
QString topic(const QString &title, const QString &body)
{
    return QStringLiteral("<h2>%1</h2>%2").arg(title.toHtmlEscaped(), body);
}
QString para(const QString &text) { return QStringLiteral("<p>%1</p>").arg(text.toHtmlEscaped()); }
QString bullets(const QStringList &items)
{
    QString html = QStringLiteral("<ul>");
    for (const QString &item : items)
        html += QStringLiteral("<li>%1</li>").arg(item.toHtmlEscaped());
    return html + QStringLiteral("</ul>");
}
}

HelpWindow::HelpWindow(QWidget *parent) : QDialog(parent)
{
    setWindowTitle(tr("DarnToc Help"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    setAttribute(Qt::WA_DeleteOnClose);
    resize(700, 780);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *browser = new QTextBrowser(this);
    browser->setOpenExternalLinks(true);
    layout->addWidget(browser);

    QString html = QStringLiteral("<style>body{margin:20px;} h1{font-size:22pt;} h2{font-size:15pt; margin-top:18px;} "
                                  "td{padding:2px 14px 2px 0;} .key{font-family:Consolas,monospace; font-weight:bold;}</style>");
    html += QStringLiteral("<h1>%1</h1>").arg(tr("DarnToc Help").toHtmlEscaped());
    html += para(tr("DarnToc: find the frames you want in a Blackmagic RAW, ProRes or CinemaDNG clip and save them as a new, lossless clip in the same format."));

    html += topic(tr("Open a clip"),
        para(tr("Press Ctrl+O, or drag a .braw or ProRes .mov file onto the window. You can also right-click a clip in Explorer and choose Open with → DarnToc."))
        + para(tr("A CinemaDNG clip is a folder with one .dng file per frame. Drag the folder onto the window, or press Ctrl+O and choose any frame in it. Each clip needs a folder of its own."))
        + para(tr("Press Ctrl+→ to open the next clip in the same folder, or Ctrl+← for the previous one, in Explorer's name order. It works in the picture-only view too. Files DarnToc can't open are skipped."))
        + para(tr("Very large clips open quickly. Nothing is copied until you export.")));

    html += topic(tr("Find your frames"),
        para(tr("Drag across the filmstrip or the timeline to scrub. Press Space to play from the playhead to the Out point."))
        + bullets({tr("← / →  step one frame"),
                   tr("Shift+← / Shift+→  step ten frames (or Shift-click the step buttons)"),
                   tr("↑ / ↓  jump to the In or Out point"),
                   tr("Ctrl+G  go to an exact frame or timecode"),
                   tr("J / K / L  shuttle: L plays forward, J backward. Press again for 2×, 4×, 8×. K stops."),
                   tr("Hold K and tap J or L to step one frame. Hold K with J or L to play at half speed, with sound.")})
        + para(tr("The green strip under the filmstrip is the clip's sound, so you can spot a clap, a word or a bang and scrub straight to it. Red marks where the sound clipped."))
        + para(tr("If the sound is too quiet to follow, press Y to make it louder or B to make it quieter, or click the dB number beside the mute button. The green strip grows and shrinks to match, and sudden loud noises are held back. It goes back to 0 for each clip, and exported files are not changed.")));

    html += topic(tr("Keep, discard and stars"),
        para(tr("Press P to mark a clip to keep, or X to discard. Press the same key again to clear it. Press 1 to 5 to give it stars, and 0 to clear them. You can also click them under the picture."))
        + para(tr("Discard is only a mark: DarnToc never deletes a clip."))
        + para(tr("Marks and stars are kept on this PC; nothing is written to your cards or clips. DarnToc knows a clip by its name and size, so they're still there if you copy it to another drive, but not if you rename it."))
        + para(tr("File → Save Ratings List… saves the marked and starred clips in the open clip's folder as a list you can open in Excel.")));

    html += topic(tr("Mark In and Out"),
        para(tr("Move to the first frame you want and press I. Move to the last frame and press O. Both frames are included in the trim."))
        + para(tr("Setting In after the current Out (or Out before In) starts a fresh range, so you can always mark from wherever you are."))
        + para(tr("To be exact, click the Frame, In or Out number under the timeline and type:"))
        + bullets({tr("a frame number: 405"), tr("a timecode: 06:40:18:05"), tr("an offset from the playhead: +5 or -10")})
        + para(tr("You can also drag the blue handles at either end of the selected range.")));

    html += topic(tr("Export one range"),
        para(tr("Press Ctrl+E (Export Trim…) and choose where to save. Frames are copied exactly as recorded. Nothing is re-encoded, so quality is identical to the original, and DaVinci Resolve treats the file just like the original: Blackmagic RAW stays Blackmagic RAW, ProRes stays ProRes."))
        + para(tr("A CinemaDNG trim is a new folder, with exact copies of the frames under their own names, and the WAV sound cut to match. An existing folder is never replaced: a number is added to the name instead."))
        + para(tr("A progress window shows how much has been written and roughly how long is left. Big ranges can take several minutes, especially from an external drive.")));

    html += topic(tr("Export several ranges: the queue"),
        para(tr("After marking a range, press A to save it to the Export Queue. The panel opens on the right; Ctrl+Shift+E shows or hides it. Ranges from different clips can share the queue, and it's remembered when you quit."))
        + bullets({tr("Show: reopen that clip at that range"), tr("Rename: set the exported file's name"),
                   tr("Export to Folder…: export everything not yet exported, one file per range")})
        + para(tr("Queued ranges appear as orange bars on the timeline. Exported ones get a green tick; Remove Exported tidies the list."))
        + para(tr("Prefer the queue on the left? Choose View → Export Queue on Left. DarnToc remembers your choice.")));

    html += topic(tr("How exports are kept safe"),
        para(tr("Every export is first written as “name.partial.braw” (or “name.partial.mov” for ProRes, or a folder “name.partial” for CinemaDNG). When the copy finishes, the app reopens the new clip and checks it has exactly the right number of frames. Only then is it renamed to its final name."))
        + para(tr("If an export fails, is cancelled, or the PC is interrupted, you won't be left with a damaged file that looks like a finished clip. The PC also won't go to sleep during an export."))
        + para(tr("In the queue, existing files are never overwritten: a number is added to the name instead.")));

    html += topic(tr("Preview options"),
        para(tr("The LUT menu chooses what the preview is shown through. It only affects the preview; exports keep the camera's original settings."))
        + para(tr("If a clip has a LUT built in, DarnToc uses it, even if the camera recorded it switched off, as many do. Otherwise Rec.709 shows Blackmagic RAW log footage with normal contrast."))
        + para(tr("Choose Add LUT… to use your own .cube files. DarnToc keeps its own copies, and remembers your choice for each kind of footage, such as Blackmagic Design Film Gen 5 or Apple Log."))
        + para(tr("Pick a LUT made for the log your camera records. One made for a different log gives wrong colours."))
        + para(tr("Press D to switch the LUT or Rec.709 preview off and on, to compare."))
        + para(tr("Press C to flip between the last two LUTs you chose for that kind of footage. The name of the one you're seeing appears over the picture."))
        + para(tr("The 1/2 menu sets preview resolution. Lower is smoother when scrubbing; exports are always full resolution."))
        + para(tr("The sun button brightens or darkens the preview by up to 5 stops, for clips too dark or bright to judge. It goes back to 0 for each clip you open. Exported files are not changed."))
        + para(tr("If a clip was shot at the wrong white balance, the sun button also has temperature and tint. T makes the preview warmer and V cooler; Shift+T makes it more magenta and Shift+V greener. Exported files are not changed."))
        + para(tr("For Blackmagic RAW and CinemaDNG this changes how the camera's raw data is developed, and DarnToc shows the temperature in kelvin. ProRes has no such setting, so there it's an approximation, for viewing only."))
        + para(tr("Exposure, temperature, tint and volume go back to 0 for each clip. To go through several similar clips, choose View → Keep Exposure, Colour and Volume for Next Clip, or tick it under the sun or dB button. DarnToc remembers your choice."))
        + para(tr("ProRes clips are shown as recorded until you choose a LUT, so log footage such as Apple Log looks flat. Your own LUTs can't be used on ProRes RAW."))
        + para(tr("DarnToc develops CinemaDNG to a normal picture itself, so it may look a little different in Resolve. Your own LUTs can't be used on it."))
        + para(tr("Press M to mute or unmute playback sound.")));

    html += topic(tr("Picture only, full screen"),
        para(tr("Press F to fill the screen with the picture, with just the filmstrip and sound below it. Press F or Esc to go back."))
        + para(tr("The usual keys work here: play, shuttle, step, mark In and Out, mute and add to the queue."))
        + para(tr("With the mouse, drag across the filmstrip or sound to scrub, and drag the blue handles below to set In and Out. Or right-click to set In or Out at the playhead."))
        + para(tr("U brightens and N darkens the preview by half a stop at a time. These keys work in the normal window too. Exported files are not changed."))
        + para(tr("Hold Ctrl+I to see Clip Info over the picture. It goes away when you let go.")));

    html += topic(tr("Clip Info"),
        para(tr("Press Ctrl+I for camera, lens, scene and take, and recording date, plus ISO, white balance and other values for the frame under the playhead."))
        + para(tr("Exported trims keep all of this metadata. If a clip has a .sidecar file (written by DaVinci Resolve's Update Sidecar), its settings are written into the exported trim too."))
        + para(tr("ProRes clips carry less metadata: usually camera, codec, timecode, colour and recording date, with no per-frame values. Exported ProRes trims keep what the original has.")));

    html += topic(tr("File dates in the future"),
        para(tr("If a camera's clock was set wrong, a clip can have a file date later than today. DarnToc offers to correct the file date of the original and of trims exported from it. Only the file's Created and Modified dates change; the timecode and metadata inside the clip are untouched.")));

    const QList<std::pair<QString, QString>> keys{
        {QStringLiteral("Ctrl+O"), tr("Open a clip")},
        {QStringLiteral("Ctrl+← / →"), tr("Previous / next clip in the folder")},
        {QStringLiteral("P / X"), tr("Mark to keep / discard")},
        {QStringLiteral("1–5 / 0"), tr("Give stars / clear them")},
        {tr("Space"), tr("Play / pause")},
        {QStringLiteral("← / →"), tr("Step one frame")},
        {QStringLiteral("Shift+← / →"), tr("Step ten frames")},
        {QStringLiteral("↑ / ↓"), tr("Jump to In / Out")},
        {QStringLiteral("J / K / L"), tr("Shuttle back / stop / forward")},
        {QStringLiteral("K + J / L"), tr("Step a frame, or hold for slow play")},
        {QStringLiteral("Ctrl+G"), tr("Go to frame or timecode")},
        {QStringLiteral("I / O"), tr("Set In / Out at the playhead")},
        {QStringLiteral("M"), tr("Mute / unmute")},
        {QStringLiteral("Y / B"), tr("Preview louder / quieter")},
        {QStringLiteral("Ctrl+E"), tr("Export the current range")},
        {QStringLiteral("A"), tr("Add the range to the queue")},
        {QStringLiteral("Ctrl+Shift+E"), tr("Show / hide the queue")},
        {QStringLiteral("Ctrl+I"), tr("Clip Info")},
        {QStringLiteral("F"), tr("Picture only, full screen (Esc also closes it)")},
        {QStringLiteral("U / N"), tr("Brighten / darken the preview")},
        {QStringLiteral("T / V"), tr("Preview warmer / cooler")},
        {QStringLiteral("Shift+T / V"), tr("Preview more magenta / greener")},
        {QStringLiteral("D"), tr("LUT or Rec.709 preview off / on")},
        {QStringLiteral("C"), tr("Flip between the last two LUTs")},
        {QStringLiteral("H / F1"), tr("This help (H or Esc closes it)")},
    };
    QString table = QStringLiteral("<table>");
    for (const auto &[key, action] : keys)
        table += QStringLiteral("<tr><td class='key' align='right'>%1</td><td>%2</td></tr>").arg(key.toHtmlEscaped(), action.toHtmlEscaped());
    table += QStringLiteral("</table>");
    html += topic(tr("Keyboard shortcuts"), table);

    html += topic(tr("If something goes wrong"),
        bullets({tr("\"Can't find … Is its drive connected?\": the queue refers to a clip on a drive that isn't connected. Connect it and try again."),
                 tr("An export problem message explains what failed; nothing is saved for that range."),
                 tr("A leftover \".partial.braw\" or \".partial.mov\" file, or \".partial\" folder, can only come from a crash or the app being ended. It's safe to delete."),
                 tr("Anything else: choose Help → Send Error Report…. It makes a report file and an email to the developer (you see the email before it's sent).")}));

    browser->setHtml(html);
    browser->installEventFilter(this);   // it has the focus, so it sees H first
}

/// H closes Help, as Esc does in any dialog. Repeats are ignored, so holding H down doesn't open Help
/// and close it again.
bool HelpWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::KeyPress) {
        const auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_H && !(key->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
            if (!key->isAutoRepeat())
                close();
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

void HelpWindow::showHelp(QWidget *parent)
{
    static QPointer<HelpWindow> window;
    if (!window)
        window = new HelpWindow(parent);
    window->show();
    window->raise();
    window->activateWindow();
}
