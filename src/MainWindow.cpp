#include "MainWindow.h"

#include "AudioPlayer.h"
#include "ClipInfo.h"
#include "Diagnostics.h"
#include "Dialogs.h"
#include "FileDates.h"
#include "HelpWindow.h"
#include "SoundBoost.h"
#include "Translation.h"
#include "Exporter.h"
#include "Log.h"
#include "PreviewWidget.h"
#include "QueuePanel.h"
#include "TimelineWidget.h"
#include "Waveform.h"
#include "WrappingRow.h"
#include "braw/BrawClip.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QScreen>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QSlider>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStorageInfo>
#include <QThreadPool>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <future>
#include <tuple>

#include <windows.h>
#include <dwmapi.h>

/// The clip's name in bold, then its details, shortened with "…" to fit. A plain label would keep the window
/// wide enough for all of it, which pushes the window off a small screen when the export queue is shown.
class ClipLabel : public QLabel
{
public:
    using QLabel::QLabel;
    void setClip(const QString &name, const QString &details)
    {
        m_name = name;
        m_details = details;
        setToolTip(name + QLatin1Char('\n') + details);
        update();
    }
    QSize sizeHint() const override { return {200, fontMetrics().height()}; }
    QSize minimumSizeHint() const override { return {80, fontMetrics().height()}; }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        if (m_name.isEmpty()) {
            QLabel::paintEvent(event);
            return;
        }
        QPainter p(this);
        p.setPen(palette().color(foregroundRole()));
        QFont bold = font();
        bold.setBold(true);
        const QFontMetrics boldMetrics(bold);
        const QString name = boldMetrics.elidedText(m_name, Qt::ElideMiddle, width());
        p.setFont(bold);
        p.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter, name);
        const int x = boldMetrics.horizontalAdvance(name) + fontMetrics().horizontalAdvance(QStringLiteral("  "));
        const int room = width() - x;
        if (room < fontMetrics().horizontalAdvance(QStringLiteral("0000…")))
            return;
        p.setFont(font());
        p.drawText(QRect(x, 0, room, height()), Qt::AlignLeft | Qt::AlignVCenter,
                   fontMetrics().elidedText(m_details, Qt::ElideRight, room));
    }

private:
    QString m_name, m_details;
};

namespace {
const QString kSeparator = QStringLiteral("  ·  ");

/// "+20", "−5" or "0".
QString signedText(double value, int decimals = 0)
{
    if (value == 0)
        return QStringLiteral("0");
    return (value > 0 ? QStringLiteral("+") : QStringLiteral("−")) + QString::number(std::abs(value), 'f', decimals);
}

const QString kAdjustedStyle = QStringLiteral("color: #d97706;");   // a preview setting that isn't 0

QString durationText(int frames, double fps)
{
    if (fps <= 0)
        return QStringLiteral("%1 fr").arg(frames);
    const int rate = qMax(int(qRound(fps)), 1);
    const int total = frames / rate;
    return QStringLiteral("%1:%2:%3:%4").arg(total / 3600, 2, 10, QLatin1Char('0'))
        .arg(total / 60 % 60, 2, 10, QLatin1Char('0')).arg(total % 60, 2, 10, QLatin1Char('0'))
        .arg(frames % rate, 2, 10, QLatin1Char('0'));
}

QFrame *verticalDivider(QWidget *parent)
{
    auto *line = new QFrame(parent);
    line->setFrameShape(QFrame::VLine);
    line->setFrameShadow(QFrame::Sunken);
    line->setFixedHeight(20);
    return line;
}
}

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent)
{
    m_exporter = new Exporter(this);
    connect(m_exporter, &Exporter::runFinished, this, &MainWindow::onExportFinished);
    connect(m_exporter, &Exporter::jobSucceeded, this, [this](const ExportJob &job, const QString &) {
        for (QueueItem &item : m_queue)
            if (!job.queueItemId.isNull() && item.id == job.queueItemId)
                item.exported = true;
        queueChanged();
    });
    m_queue = QueueStore::load();

    m_playTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_playTimer, &QTimer::timeout, this, &MainWindow::playTick);
    m_slowTimer.setSingleShot(true);
    m_slowTimer.setInterval(300);   // how long J/L must be held with K before a step becomes slow play
    connect(&m_slowTimer, &QTimer::timeout, this, [this] {
        if (m_kHeld && m_slowKey != 0)
            shuttleSlow(m_slowKey == Qt::Key_L);
    });

    buildUi();
    buildQueueDock();
    buildMenus();
    showSoundBoost();
    showRating();
    setAcceptDrops(true);
    setFocusPolicy(Qt::StrongFocus);
    updateControls();
    resize(QSize(1100, 780).boundedTo(screen()->availableSize() - QSize(0, 40)));   // 40: the title bar
    QSettings settings;
    restoreGeometry(settings.value(QStringLiteral("window/geometry")).toByteArray());
    queueChanged();
    QTimer::singleShot(0, this, [this] { setFocus(); });
}

MainWindow::~MainWindow()
{
    if (m_backgroundCancel)
        m_backgroundCancel->store(true);
    m_audio.reset();
}

QToolButton *MainWindow::makeTransportButton(QStyle::StandardPixmap icon, const QString &tip)
{
    auto *button = new QToolButton(this);
    button->setIcon(style()->standardIcon(icon));
    button->setIconSize(QSize(22, 22));
    button->setAutoRaise(true);
    button->setToolTip(tip);
    button->setFocusPolicy(Qt::NoFocus);
    return button;
}

void MainWindow::buildUi()
{
    setWindowTitle(QStringLiteral("DarnToc"));

    auto *central = new QWidget(this);
    auto *layout = new QVBoxLayout(central);
    layout->setContentsMargins(10, 8, 10, 6);
    layout->setSpacing(8);

    // Top bar
    // Bars are widgets of their own, so the picture-only view can hide them.
    const auto addBar = [central, layout] {
        auto *bar = new QWidget(central);
        auto *row = new WrappingRow(bar);
        layout->addWidget(bar);
        return std::pair(bar, row);
    };
    WrappingRow *top = nullptr;
    std::tie(m_topBar, top) = addBar();
    auto *openButton = new QPushButton(tr("Open…"), central);
    openButton->setToolTip(tr("Open a .braw, ProRes .mov or CinemaDNG clip (Ctrl+O). You can also drag one onto the window."));
    connect(openButton, &QPushButton::clicked, this, &MainWindow::presentOpenDialog);
    m_previousClipButton = makeTransportButton(QStyle::SP_ArrowLeft, tr("Open the previous clip in this folder (Ctrl+←)"));
    m_previousClipButton->setAccessibleName(tr("Previous Clip"));
    m_nextClipButton = makeTransportButton(QStyle::SP_ArrowRight, tr("Open the next clip in this folder (Ctrl+→)"));
    m_nextClipButton->setAccessibleName(tr("Next Clip"));
    connect(m_previousClipButton, &QToolButton::clicked, this, [this] { openAdjacentClip(false); });
    connect(m_nextClipButton, &QToolButton::clicked, this, [this] { openAdjacentClip(true); });
    m_clipLabel = new ClipLabel(central);
    m_infoButton = new QPushButton(tr("Clip Info"), central);
    m_infoButton->setToolTip(tr("Show camera, lens and per-frame metadata for this clip (Ctrl+I)"));
    connect(m_infoButton, &QPushButton::clicked, this, &MainWindow::showClipInfo);
    m_addQueueButton = new QPushButton(tr("Add to Queue"), central);
    m_addQueueButton->setToolTip(tr("Save the current In–Out range to the export queue (A)"));
    connect(m_addQueueButton, &QPushButton::clicked, this, &MainWindow::addCurrentRangeToQueue);
    m_queueButton = new QPushButton(central);
    m_queueButton->setCheckable(true);
    m_queueButton->setToolTip(tr("Show or hide the export queue of saved ranges (Ctrl+Shift+E)"));
    top->addWidget(openButton);
    top->addWidget(m_previousClipButton);
    top->addWidget(m_nextClipButton);
    top->addWidget(m_clipLabel, true);
    top->startGroup(true);
    top->addWidget(m_infoButton);
    top->addWidget(m_addQueueButton);
    top->addWidget(m_queueButton);

    m_preview = new PreviewWidget(central);
    m_preview->setPlaceholder(tr("Open a Blackmagic RAW, ProRes or CinemaDNG clip (Ctrl+O), or drop one here."));
    layout->addWidget(m_preview, 1);

    m_timeline = new TimelineWidget(central);
    connect(m_timeline, &TimelineWidget::scrubbed, this, [this](int f) { stopPlayback(); seek(f); });
    connect(m_timeline, &TimelineWidget::inDragged, this, [this](int f) {
        stopPlayback();
        dragIn(f);
        showViewerNote(tr("In") + QStringLiteral("  ") + timecode(m_inFrame));
    });
    connect(m_timeline, &TimelineWidget::outDragged, this, [this](int f) {
        stopPlayback();
        dragOut(f);
        showViewerNote(tr("Out") + QStringLiteral("  ") + timecode(m_outFrame));
    });
    layout->addWidget(m_timeline);

    // Transport and actions
    WrappingRow *controls = nullptr;
    std::tie(m_controlsBar, controls) = addBar();
    controls->setSpacing(10);
    m_goInButton = makeTransportButton(QStyle::SP_MediaSkipBackward, tr("Jump to the In point (Up)"));
    m_backButton = makeTransportButton(QStyle::SP_MediaSeekBackward, tr("Back one frame (Left). Shift+Left goes back 10."));
    m_playButton = makeTransportButton(QStyle::SP_MediaPlay, tr("Play from here to the Out point (Space)"));
    m_forwardButton = makeTransportButton(QStyle::SP_MediaSeekForward, tr("Forward one frame (Right). Shift+Right goes forward 10."));
    m_goOutButton = makeTransportButton(QStyle::SP_MediaSkipForward, tr("Jump to the Out point (Down)"));
    m_muteButton = makeTransportButton(QStyle::SP_MediaVolume, tr("Mute playback (M)"));
    connect(m_goInButton, &QToolButton::clicked, this, &MainWindow::goToIn);
    connect(m_backButton, &QToolButton::clicked, this, [this] { step((QApplication::keyboardModifiers() & Qt::ShiftModifier) ? -10 : -1); });
    connect(m_playButton, &QToolButton::clicked, this, &MainWindow::togglePlay);
    connect(m_forwardButton, &QToolButton::clicked, this, [this] { step((QApplication::keyboardModifiers() & Qt::ShiftModifier) ? 10 : 1); });
    connect(m_goOutButton, &QToolButton::clicked, this, &MainWindow::goToOut);
    connect(m_muteButton, &QToolButton::clicked, this, [this] { setMuted(!m_muted); });
    for (QToolButton *b : {m_goInButton, m_backButton, m_playButton, m_forwardButton, m_goOutButton})
        controls->addWidget(b);
    controls->addWidget(verticalDivider(central));
    controls->startGroup(false);
    controls->addWidget(m_muteButton);
    m_keepsViewSettings = QSettings().value(QStringLiteral("preview/keepSettings"), false).toBool();
    m_boostButton = new QPushButton(central);
    m_boostButton->setAccessibleName(tr("Preview volume"));
    m_boostButton->setToolTip(tr("Make the preview louder or quieter (Y / B), for clips with very quiet or loud sound. Exported files are not changed."));
    // Wide enough for any value, so the buttons after it stay put as it changes.
    m_boostButton->setText(QStringLiteral("+30 dB"));
    m_boostButton->setFixedWidth(m_boostButton->sizeHint().width());
    buildBoostPopup();
    controls->addWidget(m_boostButton);

    m_inButton = new QPushButton(tr("Set In (I)"), central);
    m_inButton->setToolTip(tr("Make the current frame the first frame of the trim (I)"));
    m_outButton = new QPushButton(tr("Set Out (O)"), central);
    m_outButton->setToolTip(tr("Make the current frame the last frame of the trim (O)"));
    connect(m_inButton, &QPushButton::clicked, this, &MainWindow::setIn);
    connect(m_outButton, &QPushButton::clicked, this, &MainWindow::setOut);
    controls->addWidget(m_inButton);
    controls->addWidget(m_outButton);
    controls->startGroup(true);

    m_lookButton = new QPushButton(central);
    m_lookButton->setAccessibleName(tr("Preview LUT"));
    m_lookButton->setAutoDefault(false);
    m_lookMenu = new QMenu(m_lookButton);
    m_lookMenu->setToolTipsVisible(true);
    connect(m_lookMenu, &QMenu::aboutToShow, this, &MainWindow::buildLookMenu);
    m_lookButton->setMenu(m_lookMenu);
    m_scaleCombo = new QComboBox(central);
    m_scaleCombo->addItems({tr("Full"), QStringLiteral("1/2"), QStringLiteral("1/4"), QStringLiteral("1/8")});
    m_previewScale = PreviewScale(qBound(int(PreviewScale::Full),
        QSettings().value(QStringLiteral("preview/scale"), int(PreviewScale::Half)).toInt(), int(PreviewScale::Eighth)));
    m_scaleCombo->setCurrentIndex(int(m_previewScale));
    m_scaleCombo->setToolTip(tr("Preview resolution. Lower is faster; exports are always full quality."));
    connect(m_scaleCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
        m_previewScale = PreviewScale(i);
        QSettings().setValue(QStringLiteral("preview/scale"), i);
        requestFrame(m_currentFrame);
    });
    m_exposureButton = new QPushButton(central);
    m_exposureButton->setAccessibleName(tr("Preview exposure"));
    m_exposureButton->setToolTip(tr("Preview exposure (U / N), temperature (T / V) and tint (Shift+T / Shift+V). Exported files are not changed."));
    buildExposurePopup();
    m_exportButton = new QPushButton(tr("Export Trim…"), central);
    m_exportButton->setDefault(true);
    m_exportButton->setToolTip(tr("Save frames In to Out as a new lossless clip (Ctrl+E)"));
    connect(m_exportButton, &QPushButton::clicked, this, &MainWindow::presentExportDialog);
    controls->addWidget(m_lookButton);
    controls->addWidget(m_exposureButton);
    controls->addWidget(new QLabel(tr("Preview"), central));
    controls->addWidget(m_scaleCombo);
    controls->addWidget(m_exportButton);

    // Readouts
    std::tie(m_readoutsBar, m_readouts) = addBar();
    QFont mono(QStringLiteral("Consolas"));
    mono.setStyleHint(QFont::Monospace);
    m_positionLabel = new QPushButton(central);
    m_positionLabel->setToolTip(tr("Click to go to an exact frame or timecode (Ctrl+G)"));
    m_inLabel = new QPushButton(central);
    m_inLabel->setToolTip(tr("Click to type an exact In frame or timecode"));
    m_outLabel = new QPushButton(central);
    m_outLabel->setToolTip(tr("Click to type an exact Out frame or timecode"));
    for (QPushButton *b : {m_positionLabel, m_inLabel, m_outLabel}) {
        b->setFlat(true);
        b->setFont(mono);
        b->setCursor(Qt::PointingHandCursor);
        b->setFocusPolicy(Qt::NoFocus);
    }
    connect(m_positionLabel, &QPushButton::clicked, this, [this] { openEntry(EntryTarget::Playhead); });
    connect(m_inLabel, &QPushButton::clicked, this, [this] { openEntry(EntryTarget::InPoint); });
    connect(m_outLabel, &QPushButton::clicked, this, [this] { openEntry(EntryTarget::OutPoint); });
    m_durationLabel = new QLabel(central);
    m_durationLabel->setFont(mono);
    for (QWidget *w : std::initializer_list<QWidget *>{m_positionLabel, m_inLabel, m_outLabel, m_durationLabel}) {
        m_readouts->addWidget(w);
        m_readouts->startGroup(true);
    }
    buildRatingBar(m_readouts);

    // Nothing but the window takes the keyboard, so Space, J/K/L and the arrows always reach it.
    for (QWidget *w : central->findChildren<QWidget *>())
        w->setFocusPolicy(Qt::NoFocus);

    setCentralWidget(central);
    central->setMouseTracking(true);     // moving the mouse brings the pointer back in the picture-only view
    m_preview->setMouseTracking(true);
    m_timeline->setMouseTracking(true);
    central->installEventFilter(this);
    m_preview->installEventFilter(this);
    m_timeline->installEventFilter(this);

    const QString sdk = BrawClip::sdkVersion();
    statusBar()->showMessage(sdk.isEmpty() ? tr("Blackmagic RAW SDK not found")
                                           : tr("Blackmagic RAW SDK %1").arg(sdk));
    Log::info(QStringLiteral("Blackmagic RAW SDK: %1").arg(sdk.isEmpty() ? QStringLiteral("not found") : sdk));
}

// ---- Opening ---------------------------------------------------------------------------------

void MainWindow::presentOpenDialog()
{
    const QString start = m_clip ? QFileInfo(m_clip->path()).absolutePath() : QString();
    const QString path = QFileDialog::getOpenFileName(this, tr("Open Clip"), start, Clip::openFilter());
    if (!path.isEmpty())
        openClip(path);
}

void MainWindow::openClip(const QString &given, std::function<void()> then,
                          std::function<void(const QString &)> onFailure, bool checkFileDate)
{
    if (m_exporter->isRunning())
        return;
    const QString path = Clip::clipPath(given);   // one frame stands for its CinemaDNG clip
    stopPlayback();
    const int generation = ++m_openGeneration;
    m_requestedPath = path;
    m_openingName = QFileInfo(path).fileName();
    Log::info(QStringLiteral("Open requested: %1").arg(m_openingName));
    statusBar()->showMessage(tr("Opening %1…").arg(m_openingName));
    updateControls();

    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, path, generation, then, onFailure, checkFileDate] {
        QElapsedTimer timer;
        timer.start();
        Log::info(QStringLiteral("Source: %1").arg(Diagnostics::describeFile(path)));
        Log::setActivity(QStringLiteral("Open clip %1").arg(QFileInfo(path).fileName()));
        QString error;
        std::shared_ptr<Clip> clip = Clip::open(path, &error);
        Log::setActivity(QString());
        const qint64 ms = timer.elapsed();
        const QString ratingKey = clip ? RatingLibrary::key(path) : QString();
        QMetaObject::invokeMethod(qApp, [self, clip, error, generation, ms, ratingKey, then, onFailure, checkFileDate] {
            if (!self || generation != self->m_openGeneration)
                return;
            self->m_openingName.clear();
            if (!clip) {
                Log::error(QStringLiteral("Open failed: %1").arg(error));
                self->statusBar()->clearMessage();
                self->m_requestedPath = self->m_clip ? self->m_clip->path() : QString();
                if (onFailure)
                    onFailure(error);
                else
                    QMessageBox::warning(self, tr("DarnToc"), error);
                self->updateControls();
                return;
            }
            Log::info(QStringLiteral("Opened %1 in %2 ms").arg(QFileInfo(clip->path()).fileName()).arg(ms));
            self->install(clip, ratingKey);
            if (then)
                then();
            if (!checkFileDate)
                return;
            // Let the first frame draw before asking.
            const QString openedPath = clip->path();
            QTimer::singleShot(300, self, [self, openedPath] {
                if (self && self->m_clip && self->m_clip->path() == openedPath)
                    self->offerFileDateFix(openedPath);
            });
        }, Qt::QueuedConnection);
    });
}

// ---- Next and previous clip ------------------------------------------------------------------

/// Ctrl+→ and Ctrl+←: opens the next or previous clip in the same folder, by name. Files that can't be
/// opened, such as H.264 .mov files, are passed over.
void MainWindow::openAdjacentClip(bool forward)
{
    if (!m_clip || m_exporter->isRunning())
        return;
    if (m_listingFolder) {   // one at a time, so quick presses each count
        m_waitingSteps << forward;
        return;
    }
    m_listingFolder = true;
    const QString from = m_requestedPath;
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, from, forward] {
        ClipFolder folder;
        const bool listed = ClipFolder::containing(from, &folder);
        const QStringList candidates = folder.from(from, forward);
        QMetaObject::invokeMethod(qApp, [self, from, forward, listed, folder, candidates] {
            if (!self)
                return;
            self->m_listingFolder = false;
            if (self->m_requestedPath != from || self->m_exporter->isRunning()) {   // another clip was opened meanwhile
                self->m_waitingSteps.clear();
                return;
            }
            if (!listed) {
                self->m_waitingSteps.clear();
                const QString name = QDir::toNativeSeparators(QFileInfo(from).absolutePath());
                Log::error(QStringLiteral("Couldn't list the folder %1").arg(name));
                QMessageBox::warning(self, tr("DarnToc"), tr("Can't find %1. Is its drive connected?").arg(name));
                return;
            }
            self->openFirstOf(candidates, folder, forward);
            if (!self->m_waitingSteps.isEmpty())
                self->openAdjacentClip(self->m_waitingSteps.takeFirst());
        }, Qt::QueuedConnection);
    });
}

void MainWindow::openFirstOf(const QStringList &candidates, const ClipFolder &folder, bool forward, const QStringList &skipped)
{
    const QString skippedNote = skipped.isEmpty() ? QString()
        : kSeparator + (skipped.size() == 1 ? tr("Skipped %1").arg(skipped.first()) : tr("Skipped %1 files").arg(skipped.size()));
    if (candidates.isEmpty()) {
        showViewerNote((forward ? tr("Last clip in this folder") : tr("First clip in this folder")) + skippedNote, true);
        return;
    }
    const QString path = candidates.first();
    const QString name = QFileInfo(path).fileName();
    // The file date question would interrupt every step through a card from a camera with a wrong clock.
    // It's still asked when the clip is opened any other way.
    openClip(path, [this, path, name, folder, skippedNote] {
        QString note = QStringLiteral("%1 / %2").arg(folder.position(path)).arg(folder.clips.size()) + kSeparator + name + skippedNote;
        // Kept settings are named, as the picture-only view has no buttons to show them.
        if (m_clip->previewExposure() != 0)
            note += kSeparator + m_exposureValue->text();
        if (!m_clip->previewWhiteBalance().isNone())
            note += kSeparator + whiteBalanceText();
        if (m_clip->hasAudio() && m_soundBoost != 0)
            note += kSeparator + soundBoostText();
        showViewerNote(note, true);
    }, [this, candidates, name, folder, forward, skipped](const QString &error) {
        Log::info(QStringLiteral("Passed over %1: %2").arg(name, error));
        openFirstOf(candidates.mid(1), folder, forward, skipped + QStringList{name});
    }, false);
}

void MainWindow::install(std::shared_ptr<Clip> clip, const QString &ratingKey)
{
    if (m_backgroundCancel)
        m_backgroundCancel->store(true);
    m_backgroundCancel = std::make_shared<std::atomic<bool>>(false);

    m_audio.reset();
    if (m_keepsViewSettings) {
        if (m_clip) {
            clip->setPreviewExposure(m_clip->previewExposure());
            clip->setPreviewWhiteBalance(m_clip->previewWhiteBalance());
        }
    } else {
        m_soundBoost = 0;
    }
    m_clip = clip;
    m_ratingKey = ratingKey;
    m_audio = AudioPlayer::create(clip);
    if (m_audio)
        m_audio->setMuted(m_muted);
    showSoundBoost();   // also tells the player and the waveform
    m_timecodeCache.clear();
    m_currentFrame = 0;
    m_inFrame = 0;
    m_outFrame = lastFrame();
    m_awaitingFirstFrame = true;
    m_exposureSettle.stop();
    m_exposurePopup->hide();
    m_shotKelvin = 0;
    showPreviewExposure();   // back to 0 for each clip opened, unless the user keeps it
    readShotKelvin();
    showRating();
    m_preview->setPlaceholder(QString());   // not between one clip and the next
    m_preview->setImage(QImage());
    m_timeline->setClip(frameCount(), clip->frameRate(), clip->hasAudio());
    m_timeline->setPositions(0, m_inFrame, m_outFrame);

    setWindowTitle(QStringLiteral("%1 — DarnToc").arg(QFileInfo(clip->path()).fileName()));
    QStringList details{QStringLiteral("%1×%2").arg(clip->width()).arg(clip->height()),
                        QStringLiteral("%1 fps").arg(double(clip->frameRate()), 0, 'f', 3),
                        tr("%1 frames").arg(clip->frameCount())};
    if (!clip->cameraType().isEmpty())
        details << clip->cameraType();
    if (!clip->hasAudio())
        details << tr("no audio");
    else if (const QString kHz = QString::number(clip->audioSampleRate() / 1000.0, 'f', 1); clip->audioBitDepth() > 0)
        details << tr("audio %1 ch %2 kHz %3-bit").arg(clip->audioChannelCount()).arg(kHz).arg(clip->audioBitDepth());
    else   // compressed audio has no bit depth
        details << tr("audio %1 ch %2 kHz").arg(clip->audioChannelCount()).arg(kHz);
    if (clip->hasSidecar())
        details << tr("sidecar");
    m_clipLabel->setClip(QFileInfo(clip->path()).fileName(), details.join(kSeparator));
    if (clip->format() == ClipFormat::CinemaDng)
        statusBar()->showMessage(tr("CinemaDNG · developed by DarnToc"));
    else if (clip->format() == ClipFormat::Braw)
        statusBar()->showMessage(tr("Blackmagic RAW SDK %1 · %2 decode").arg(BrawClip::sdkVersion(), clip->pipelineName()));
    else
        statusBar()->showMessage(tr("ProRes · decoded with FFmpeg"));

    m_userLutInClip.clear();
    m_look = lookFor(*clip);
    m_infoClip = {};
    applyPreviewLook(false);   // also decodes frame 0 and the filmstrip
    refreshFloatingInfo();
    generateWaveform();
    queueChanged();
}

void MainWindow::updateControls()
{
    const bool hasClip = m_clip != nullptr;
    const bool busy = m_exporter->isRunning() || !m_openingName.isEmpty();
    m_timeline->setEnabled(hasClip && !busy);
    for (QWidget *w : std::initializer_list<QWidget *>{m_goInButton, m_backButton, m_playButton, m_forwardButton,
                                                       m_goOutButton, m_inButton, m_outButton, m_exportButton})
        w->setEnabled(hasClip && !busy);
    m_muteButton->setVisible(hasClip && m_clip->hasAudio());
    m_boostButton->setVisible(hasClip && m_clip->hasAudio());
    // Not while one is opening: stepping quickly through a folder is fine.
    for (QToolButton *b : {m_previousClipButton, m_nextClipButton})
        b->setEnabled(hasClip && !m_exporter->isRunning());
    for (QAction *a : m_folderActions)
        a->setEnabled(hasClip && !m_exporter->isRunning());
    for (QPushButton *b : m_starButtons + QList<QPushButton *>{m_keepButton, m_discardButton})
        b->setEnabled(hasClip);
    m_muteButton->setIcon(style()->standardIcon(m_muted ? QStyle::SP_MediaVolumeMuted : QStyle::SP_MediaVolume));
    m_muteButton->setToolTip(m_muted ? tr("Turn sound back on (M)") : tr("Mute playback (M)"));
    m_infoButton->setEnabled(hasClip);
    m_addQueueButton->setEnabled(hasClip);
    m_scaleCombo->setEnabled(hasClip);
    m_exposureButton->setEnabled(hasClip);
    if (m_queuePanel)
        m_queuePanel->setItems(m_queue, m_clip ? m_clip->path() : QString(), hasClip, !m_exporter->isRunning());
    updateLookButton();
    if (m_fullViewAction)
        m_fullViewAction->setEnabled(hasClip && !busy);
    m_playButton->setIcon(style()->standardIcon(isPlaying() ? QStyle::SP_MediaPause : QStyle::SP_MediaPlay));
    m_playButton->setToolTip(isPlaying() ? tr("Pause (Space)") : tr("Play from here to the Out point (Space)"));
    updateLabels();
}

void MainWindow::updateLabels()
{
    if (!m_clip) {
        for (QPushButton *b : {m_positionLabel, m_inLabel, m_outLabel})
            b->setText(QString());
        m_durationLabel->clear();
        return;
    }
    const int selection = m_outFrame - m_inFrame + 1;
    m_positionLabel->setText(tr("Frame %1  %2").arg(m_currentFrame).arg(timecode(m_currentFrame)));
    m_inLabel->setText(tr("In %1  %2").arg(m_inFrame).arg(timecode(m_inFrame)));
    m_outLabel->setText(tr("Out %1  %2").arg(m_outFrame).arg(timecode(m_outFrame)));
    m_durationLabel->setText(tr("Duration %1 fr  %2").arg(selection).arg(durationText(selection, m_clip->frameRate())));
    // Room for the numbers to reach the clip's longest, so the readouts don't jump between lines as it plays.
    const auto keepRoom = [this](QWidget *readout, int number) {
        const auto digits = QString::number(frameCount()).size() - QString::number(number).size();
        m_readouts->setRoomToGrow(readout, int(digits) * readout->fontMetrics().horizontalAdvance(QLatin1Char('0')));
    };
    keepRoom(m_positionLabel, m_currentFrame);
    keepRoom(m_inLabel, m_inFrame);
    keepRoom(m_outLabel, m_outFrame);
    keepRoom(m_durationLabel, selection);
    m_timeline->setPositions(m_currentFrame, m_inFrame, m_outFrame);
}

// ---- Navigation ------------------------------------------------------------------------------

void MainWindow::seek(int frame)
{
    if (!m_clip)
        return;
    const int clamped = qBound(0, frame, lastFrame());
    if (clamped == m_currentFrame && !m_awaitingFirstFrame && m_pendingFrame < 0 && !m_isDecoding)
        return;
    m_currentFrame = clamped;
    requestFrame(clamped);
    updateLabels();
    refreshFloatingInfo();
}

void MainWindow::step(int delta)
{
    stopPlayback();
    seek(m_currentFrame + delta);
}

/// Setting In after the current Out releases Out to the end of the clip (and vice versa),
/// so you can always mark a new range wherever the playhead is.
void MainWindow::setIn()
{
    if (!m_clip)
        return;
    if (m_currentFrame > m_outFrame)
        m_outFrame = lastFrame();
    m_inFrame = m_currentFrame;
    updateLabels();
}

void MainWindow::setOut()
{
    if (!m_clip)
        return;
    if (m_currentFrame < m_inFrame)
        m_inFrame = 0;
    m_outFrame = m_currentFrame;
    updateLabels();
}

/// Handle drags clamp instead, so dragging one handle past the other just stops there.
void MainWindow::dragIn(int frame)
{
    m_inFrame = qBound(0, frame, m_outFrame);
    seek(m_inFrame);
    updateLabels();
}

void MainWindow::dragOut(int frame)
{
    m_outFrame = qBound(m_inFrame, frame, lastFrame());
    seek(m_outFrame);
    updateLabels();
}

void MainWindow::goToIn() { stopPlayback(); seek(m_inFrame); }
void MainWindow::goToOut() { stopPlayback(); seek(m_outFrame); }

// ---- Playback --------------------------------------------------------------------------------

void MainWindow::togglePlay() { isPlaying() ? stopPlayback() : play(); }

/// Space: play from the playhead to the Out point at normal speed.
void MainWindow::play()
{
    if (!m_clip || isPlaying())
        return;
    if (m_currentFrame >= m_outFrame)
        seek(m_inFrame);
    startPlayback(1, m_outFrame);
}

/// J (backwards) and L (forwards). Pressing again the same way speeds up: 1×, 2×, 4×, 8×.
/// Pressing the other way starts at 1× in that direction. Shuttling runs to the ends of the
/// clip, not just In/Out, so you can look either side of the range.
void MainWindow::shuttle(bool forward)
{
    if (!m_clip)
        return;
    const double sign = forward ? 1 : -1;
    double speed = 1;
    if (isPlaying() && m_playRate * sign > 0 && std::abs(m_playRate) >= 1)
        speed = qMin(std::abs(m_playRate) * 2, kMaxShuttleSpeed);
    startShuttle(speed * sign);
}

/// K held with J or L: half speed, with sound, for finding a frame by ear.
void MainWindow::shuttleSlow(bool forward) { startShuttle(forward ? 0.5 : -0.5); }

void MainWindow::startShuttle(double rate)
{
    const int limit = rate > 0 ? lastFrame() : 0;
    if (rate > 0 ? m_currentFrame >= limit : m_currentFrame <= limit) {
        stopPlayback();
        return;
    }
    startPlayback(rate, limit);
}

/// Video follows the wall clock from the moment audio starts, so it stays in step with sound
/// and drops frames rather than drifting when decode can't keep up.
void MainWindow::startPlayback(double rate, int limit)
{
    if (!m_clip || rate == 0)
        return;
    const double fps = qMax(double(m_clip->frameRate()), 1.0);
    m_playRate = rate;
    m_playStartFrame = m_currentFrame;
    m_playLimit = limit;
    if (m_audio)
        m_audio->play(m_playStartFrame, limit, fps, rate);
    m_playClock.start();
    m_playTimer.start(qMax(4, int(500.0 / (fps * std::abs(rate)))));
    updateControls();
}

void MainWindow::playTick()
{
    if (!m_clip || !isPlaying()) {
        m_playTimer.stop();
        return;
    }
    const double fps = qMax(double(m_clip->frameRate()), 1.0);
    const int moved = int(std::trunc(m_playClock.nsecsElapsed() / 1e9 * fps * m_playRate));
    const int target = m_playStartFrame + moved;
    if (m_playRate > 0 ? target > m_playLimit : target < m_playLimit) {
        const int limit = m_playLimit;
        stopPlayback();
        seek(limit);
        return;
    }
    if (target != m_currentFrame)
        seek(target);
}

void MainWindow::stopPlayback()
{
    if (!isPlaying() && !m_playTimer.isActive())
        return;
    m_playRate = 0;
    m_playTimer.stop();
    if (m_audio)
        m_audio->stop();
    updateControls();
    if (decodeScale() != m_previewScale)
        requestFrame(m_currentFrame);   // a still picture is sharper in the picture-only view
}

void MainWindow::setMuted(bool muted)
{
    m_muted = muted;
    if (m_audio)
        m_audio->setMuted(muted);
    updateControls();
}

void MainWindow::endSlowShuttle()
{
    m_slowTimer.stop();
    if (m_slowKey == 0)
        return;
    m_slowKey = 0;
    if (isSlowShuttle())
        stopPlayback();
}

// ---- Keys ------------------------------------------------------------------------------------
// J / K / L as in DaVinci Resolve: L plays forward (again for 2×, 4×, 8×), J the same backwards,
// K stops. Hold K and tap J or L to step one frame; hold K with J or L to play at ½× while held.

void MainWindow::keyReleaseEvent(QKeyEvent *event)
{
    // Letting go of either Ctrl or I hides the info.
    if (m_floatingInfo && !event->isAutoRepeat() && (event->key() == Qt::Key_I || event->key() == Qt::Key_Control))
        setFloatingInfo(false);
    if (event->isAutoRepeat()) {
        event->accept();
        return;
    }
    // Releases always count, so K can't get stuck down.
    if (event->key() == Qt::Key_K) {
        m_kHeld = false;
        endSlowShuttle();
    } else if (event->key() == m_slowKey) {
        endSlowShuttle();
    }
    QMainWindow::keyReleaseEvent(event);
}

void MainWindow::keyPressEvent(QKeyEvent *event)
{
    const Qt::KeyboardModifiers mods = event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
    const bool shift = event->modifiers() & Qt::ShiftModifier;
    const bool once = !event->isAutoRepeat();
    // Help, with or without a clip, though not in the picture-only view, where it would cover the picture.
    if (event->key() == Qt::Key_H && mods == Qt::NoModifier) {
        if (once && !m_fullView)
            HelpWindow::showHelp(this);
        return;
    }
    if (m_fullView) {
        setCursorHidden(true);
        if (event->key() == Qt::Key_I && mods == Qt::ControlModifier) {
            setFloatingInfo(true);
            return;
        }
    }
    if (m_clip && mods == Qt::ControlModifier && (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right)) {
        if (once)
            openAdjacentClip(event->key() == Qt::Key_Right);
        return;
    }
    if (!m_clip || m_exporter->isRunning() || mods != Qt::NoModifier) {
        QMainWindow::keyPressEvent(event);
        return;
    }
    const int key = event->key();
    const bool shuttleKey = key == Qt::Key_J || key == Qt::Key_K || key == Qt::Key_L || key == Qt::Key_Space;
    if (event->isAutoRepeat() && shuttleKey) {
        event->accept();
        return;
    }

    switch (key) {
    case Qt::Key_K:
        m_kHeld = true;
        stopPlayback();
        return;
    case Qt::Key_J:
    case Qt::Key_L: {
        const bool forward = key == Qt::Key_L;
        if (m_kHeld) {
            step(forward ? 1 : -1);
            m_slowKey = key;
            m_slowTimer.start();
        } else {
            shuttle(forward);
        }
        return;
    }
    case Qt::Key_Space: togglePlay(); return;
    case Qt::Key_Left:  step(shift ? -10 : -1); return;
    case Qt::Key_Right: step(shift ? 10 : 1); return;
    case Qt::Key_Up:    goToIn(); return;
    case Qt::Key_Down:  goToOut(); return;
    case Qt::Key_Home:  stopPlayback(); seek(0); return;
    case Qt::Key_End:   stopPlayback(); seek(lastFrame()); return;
    case Qt::Key_I:     if (once) { setIn(); showViewerNote(tr("Set In")); } return;
    case Qt::Key_O:     if (once) { setOut(); showViewerNote(tr("Set Out")); } return;
    case Qt::Key_M:
        if (once && m_clip->hasAudio()) {
            setMuted(!m_muted);
            showViewerNote(m_muted ? tr("Muted") : tr("Sound on"));
        }
        return;
    case Qt::Key_A:     if (once) { addCurrentRangeToQueue(); showViewerNote(tr("Added to queue")); } return;
    case Qt::Key_F:     if (once) setFullView(!m_fullView); return;
    case Qt::Key_D:     if (once) toggleLook(); return;
    case Qt::Key_C:     if (once) flipLook(); return;
    case Qt::Key_U:
    case Qt::Key_N:
        if (nudgeDue(once)) nudgePreviewExposure(key == Qt::Key_U);
        return;
    case Qt::Key_T:
    case Qt::Key_V:
        if (nudgeDue(once)) nudgeWhiteBalance(shift, key == Qt::Key_T);
        return;
    case Qt::Key_Y:
    case Qt::Key_B:
        if (m_clip->hasAudio() && nudgeDue(once)) nudgeSoundBoost(key == Qt::Key_Y);
        return;
    case Qt::Key_P:     if (once) toggleMark(ClipRating::Mark::Keep); return;
    case Qt::Key_X:     if (once) toggleMark(ClipRating::Mark::Discard); return;
    case Qt::Key_0: case Qt::Key_1: case Qt::Key_2: case Qt::Key_3: case Qt::Key_4: case Qt::Key_5:
        if (once) setStars(key - Qt::Key_0);
        return;
    case Qt::Key_Escape:
        if (m_fullView) {
            if (once) setFullView(false);
            return;
        }
        break;
    default: break;
    }
    QMainWindow::keyPressEvent(event);
}

/// Held down, a step every 0.15 s rather than at the keyboard's repeat rate.
bool MainWindow::nudgeDue(bool firstPress)
{
    if (!firstPress && m_lastNudge.isValid() && m_lastNudge.elapsed() <= 150)
        return false;
    m_lastNudge.start();
    return true;
}

// ---- Preview ---------------------------------------------------------------------------------

/// LUT menu, made afresh each time it opens.
void MainWindow::buildLookMenu()
{
    const auto plain = [](QString text) { return text.replace(QLatin1Char('&'), QLatin1String("&&")); };
    m_lookMenu->clear();
    if (m_clip) {
        const auto addChoice = [&](const QString &text, const LookChoice &choice) {
            QAction *action = m_lookMenu->addAction(plain(text), this, [this, choice] { chooseLook(choice); });
            action->setCheckable(true);
            action->setChecked(m_lookOn && m_look == choice);
        };
        QAction *off = m_lookMenu->addAction(tr("Off"), this, &MainWindow::turnLookOff);
        off->setCheckable(true);
        off->setChecked(!m_lookOn || !m_look);
        if (m_clip->hasLUT()) {
            const LookChoice own{LookChoice::Kind::ClipLut, {}};
            addChoice(tr("From the clip: %1").arg(lookName(own)), own);
        }
        if (m_clip->canPreviewRec709())
            addChoice(tr("Rec.709"), {LookChoice::Kind::Rec709, {}});
        m_lookMenu->addSeparator();
        if (!m_clip->takesUserLUTs()) {
            m_lookMenu->addAction(m_clip->format() == ClipFormat::CinemaDng ? tr("Your own LUTs can't be used on CinemaDNG")
                                                                            : tr("Your own LUTs can't be used on ProRes RAW"))->setEnabled(false);
            m_lookMenu->addSeparator();
        } else if (!m_luts.names().isEmpty()) {
            m_lookMenu->addAction(plain(tr("Your LUTs, for %1 clips").arg(m_clip->footageType())))->setEnabled(false);
            for (const QString &name : m_luts.names())
                addChoice(name, LookChoice::user(name));
            m_lookMenu->addSeparator();
        }
    }
    m_lookMenu->addAction(tr("Add LUT…"), this, &MainWindow::addLUTs);
    if (!m_luts.names().isEmpty()) {
        QMenu *remove = m_lookMenu->addMenu(tr("Remove LUT"));
        for (const QString &name : m_luts.names())
            remove->addAction(plain(name), this, [this, name] { removeLUT(name); });
    }
}

void MainWindow::updateLookButton()
{
    m_lookButton->setEnabled(m_clip != nullptr);
    m_lookButton->setText(!m_lookOn || !m_look ? tr("LUT Off")
                          : m_look->kind == LookChoice::Kind::Rec709 ? tr("Rec.709") : tr("LUT"));
    const QString what = tr("Show the preview through a LUT (D turns it off and on, C flips between the last two). Exported files are not changed.");
    m_lookButton->setToolTip(m_look ? lookName(*m_look) + QLatin1Char('\n') + what : what);
}

QString MainWindow::lookName(const LookChoice &look) const
{
    switch (look.kind) {
    case LookChoice::Kind::ClipLut: return m_clip && !m_clip->lutTitle().isEmpty() ? m_clip->lutTitle() : tr("The clip's LUT");
    case LookChoice::Kind::Rec709:  return tr("Rec.709");
    case LookChoice::Kind::User:    break;
    }
    return look.name;
}

bool MainWindow::isUsable(const LookChoice &choice, const Clip &clip) const
{
    switch (choice.kind) {
    case LookChoice::Kind::ClipLut: return clip.hasLUT();
    case LookChoice::Kind::Rec709:  return clip.canPreviewRec709();
    case LookChoice::Kind::User:    break;
    }
    return clip.takesUserLUTs() && m_luts.names().contains(choice.name);
}

/// The clip's own LUT, otherwise Rec.709 if the SDK can convert it.
std::optional<LookChoice> MainWindow::ownLook(const Clip &clip)
{
    if (clip.hasLUT())
        return LookChoice{LookChoice::Kind::ClipLut, {}};
    if (clip.canPreviewRec709())
        return LookChoice{LookChoice::Kind::Rec709, {}};
    return std::nullopt;
}

/// The remembered choice for this kind of footage if this clip can use it, otherwise its own look.
std::optional<LookChoice> MainWindow::lookFor(const Clip &clip) const
{
    const auto choice = LutLibrary::choice(LutLibrary::Slot::Current, clip.footageType());
    return choice && isUsable(*choice, clip) ? choice : ownLook(clip);
}

/// Remembered for every clip of the same kind of footage.
void MainWindow::chooseLook(const LookChoice &choice)
{
    if (!m_clip)
        return;
    const QString footage = m_clip->footageType();
    if (m_look && *m_look != choice)
        LutLibrary::remember(*m_look, LutLibrary::Slot::Previous, footage);
    LutLibrary::remember(choice, LutLibrary::Slot::Current, footage);
    Log::info(QStringLiteral("Preview look for %1: %2").arg(footage, choice.stored()));
    m_look = choice;
    m_lookOn = true;
    applyPreviewLook(true);
}

void MainWindow::turnLookOff()
{
    if (!m_lookOn)
        return;
    m_lookOn = false;
    applyPreviewLook(true);
}

/// D key: the chosen look off and on.
void MainWindow::toggleLook()
{
    if (!m_clip)
        return;
    if (!m_look) {
        showViewerNote(m_clip->takesUserLUTs() ? tr("No LUT chosen for this clip") : tr("This clip has no LUT"));
        return;
    }
    m_lookOn = !m_lookOn;
    if (m_look->kind == LookChoice::Kind::Rec709)
        showViewerNote(m_lookOn ? tr("Rec.709 on") : tr("Rec.709 off"));
    else
        showViewerNote(m_lookOn ? tr("LUT on") + QStringLiteral("  ·  ") + lookName(*m_look) : tr("LUT off"));
    applyPreviewLook(true);
}

/// C key: back to the look chosen before this one, so pressing it again and again compares the two.
void MainWindow::flipLook()
{
    if (!m_clip)
        return;
    const auto other = LutLibrary::choice(LutLibrary::Slot::Previous, m_clip->footageType());
    if (!other || other == m_look || !isUsable(*other, *m_clip)) {
        showViewerNote(m_clip->takesUserLUTs() ? tr("Choose another LUT first, to compare") : tr("This clip has no LUT"), true);
        return;
    }
    chooseLook(*other);
    if (m_look == other)   // if the LUT couldn't be used, the error says so
        showViewerNote(lookName(*other), true);
}

void MainWindow::addLUTs()
{
    const QStringList paths = QFileDialog::getOpenFileNames(this, tr("Choose .cube files. DarnToc keeps its own copies."),
                                                            QString(), tr("LUTs (*.cube)"));
    QStringList added;
    for (const QString &path : paths) {
        QString error;
        const QString name = m_luts.add(path, &error);
        if (name.isEmpty()) {
            Log::warning(QStringLiteral("LUT %1 not added: %2").arg(QFileInfo(path).fileName(), error));
            flashError(error);
        } else {
            added << name;
        }
    }
    // Adding one LUT means wanting to see it; with several, the choice is the user's.
    if (added.size() == 1 && m_clip && m_clip->takesUserLUTs())
        chooseLook(LookChoice::user(added.first()));
}

void MainWindow::removeLUT(const QString &name)
{
    QString error;
    if (!m_luts.remove(name, &error)) {
        flashError(error);
        return;
    }
    if (m_userLutInClip == name)
        m_userLutInClip.clear();
    if (m_clip && m_look == LookChoice::user(name)) {
        m_look = lookFor(*m_clip);
        applyPreviewLook(true);
    }
}

void MainWindow::setLookOfClip()
{
    if (!m_lookOn || !m_look) {
        m_clip->setPreviewLook(m_clip->hasLUT() ? PreviewLook::NoLUT : PreviewLook::AsShot);
        return;
    }
    switch (m_look->kind) {
    case LookChoice::Kind::ClipLut: m_clip->setPreviewLook(PreviewLook::LUT); return;
    case LookChoice::Kind::Rec709:  m_clip->setPreviewLook(PreviewLook::Rec709); return;
    case LookChoice::Kind::User:    break;
    }
    const QString name = m_look->name;
    if (m_userLutInClip != name) {
        QString error;
        const std::shared_ptr<const LutCube> cube = m_luts.cube(name, &error);
        if (!cube || !m_clip->setUserLUT(cube)) {
            if (error.isEmpty())
                error = tr("“%1” can't be used on this clip.").arg(name);
            Log::error(QStringLiteral("LUT %1 not used: %2").arg(name, error));
            flashError(error);
            m_look = ownLook(*m_clip);
            setLookOfClip();
            return;
        }
        m_userLutInClip = name;
    }
    m_clip->setPreviewLook(PreviewLook::UserLUT);
}

void MainWindow::applyPreviewLook(bool keepingOldThumbnails)
{
    if (!m_clip)
        return;
    setLookOfClip();
    updateLookButton();
    requestFrame(m_currentFrame);
    generateThumbnails(keepingOldThumbnails);
}

// ---- Picture only, full screen ---------------------------------------------------------------

/// Windows 11 rounds a window's corners and draws a thin line round it, even in full screen, where the
/// desktop then shows at the edges. Windows 10 has neither and ignores this.
static void setWindowEdges(QWidget *window, bool on)
{
    constexpr DWORD kCornerPreference = 33, kBorderColour = 34;   // DWMWA_…, in newer SDK headers only
    const int corners = on ? 0 : 1;                               // default, do not round
    const COLORREF border = on ? 0xFFFFFFFF : 0xFFFFFFFE;         // default, none
    const HWND handle = reinterpret_cast<HWND>(window->winId());
    DwmSetWindowAttribute(handle, kCornerPreference, &corners, sizeof corners);
    DwmSetWindowAttribute(handle, kBorderColour, &border, sizeof border);
}

/// Only the picture, filmstrip, waveform and In/Out track.
void MainWindow::setFullView(bool on)
{
    if (on == m_fullView || (on && (!m_clip || m_exporter->isRunning())))
        return;
    m_preview->hideNote();
    setFloatingInfo(false);
    if (on) {
        m_statesBeforeFullView = windowState() & ~Qt::WindowMinimized;
        m_queueBeforeFullView = !m_queueDock->isHidden();
        m_exposurePopup->hide();
    }
    m_fullView = on;
    showRating();

    // The menu bar's shortcuts go with it: export and the queue panel need the normal window.
    for (QWidget *w : std::initializer_list<QWidget *>{menuBar(), statusBar(), m_topBar, m_controlsBar, m_readoutsBar})
        w->setVisible(!on);
    m_queueDock->setVisible(!on && m_queueBeforeFullView);
    m_timeline->setFullScreenSize(on);
    auto *layout = centralWidget()->layout();
    layout->setContentsMargins(on ? QMargins(0, 0, 0, 0) : QMargins(10, 8, 10, 6));
    layout->setSpacing(on ? 0 : 8);
    QPalette colours = on ? QPalette(Qt::black) : QPalette();
    centralWidget()->setAutoFillBackground(on);
    if (on) {
        colours.setColor(QPalette::Highlight, palette().color(QPalette::Highlight));
        colours.setColor(QPalette::Mid, QColor(56, 56, 56));   // the In/Out track, which would be black on black
    }
    centralWidget()->setPalette(colours);

    setWindowEdges(this, !on);
    setWindowState(on ? m_statesBeforeFullView | Qt::WindowFullScreen : m_statesBeforeFullView & ~Qt::WindowFullScreen);
    setCursorHidden(on);
    setFocus();
    if (!isPlaying() && m_previewScale > PreviewScale::Half)
        requestFrame(m_currentFrame);
}

/// Windows took the window out of full screen by itself: the view goes with it.
void MainWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::WindowStateChange && m_fullView && !isFullScreen())
        QTimer::singleShot(0, this, [this] { if (m_fullView && !isFullScreen()) setFullView(false); });
    if (event->type() == QEvent::ActivationChange && !isActiveWindow())
        setFloatingInfo(false);   // the key release will go to another window
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (m_cursorHidden && event->type() == QEvent::MouseMove
        && (QCursor::pos() - m_cursorHiddenAt).manhattanLength() > 3)
        setCursorHidden(false);
    if (m_cursorHidden && event->type() == QEvent::MouseButtonPress)
        setCursorHidden(false);
    if (m_fullView && event->type() == QEvent::ToolTip)
        return true;   // it would cover the picture
    if (m_fullView && event->type() == QEvent::ContextMenu) {
        showMarkMenu(static_cast<QContextMenuEvent *>(event)->globalPos());
        return true;
    }
    return QMainWindow::eventFilter(watched, event);
}

/// Set In and Set Out at the playhead, on a right-click in the picture-only view.
void MainWindow::showMarkMenu(const QPoint &position)
{
    if (!m_clip || !m_openingName.isEmpty())
        return;
    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(tr("Set In"), this, [this] { setIn(); showViewerNote(tr("Set In")); });
    menu->addAction(tr("Set Out"), this, [this] { setOut(); showViewerNote(tr("Set Out")); });
    menu->popup(position);
}

void MainWindow::setCursorHidden(bool hidden)
{
    if (hidden)
        m_cursorHiddenAt = QCursor::pos();
    if (hidden == m_cursorHidden)
        return;
    m_cursorHidden = hidden;
    if (hidden)
        centralWidget()->setCursor(Qt::BlankCursor);
    else
        centralWidget()->unsetCursor();
}

/// A short message over the picture in the picture-only view, where the buttons that would normally
/// show the change are hidden. `inBothViews` is for changes the buttons don't show either.
void MainWindow::showViewerNote(const QString &text, bool inBothViews)
{
    if (m_fullView || inBothViews)
        m_preview->showNote(text);
    else
        m_preview->hideNote();   // whatever it said is out of date now
}

/// Clip Info over the picture, while Ctrl+I is held.
void MainWindow::setFloatingInfo(bool on)
{
    if (on == m_floatingInfo)
        return;
    m_floatingInfo = on;
    if (on)
        refreshFloatingInfo();
    else
        m_preview->setInfo(QString());
}

/// One read at a time, then again if the frame has changed since.
void MainWindow::refreshFloatingInfo()
{
    if (!m_floatingInfo || !m_clip)
        return;
    if (m_infoInFlight) {
        m_infoPending = true;
        return;
    }
    if (m_infoClip.isEmpty())
        m_infoClip = m_clip->clipMetadata();
    m_infoInFlight = true;
    m_infoPending = false;
    std::shared_ptr<Clip> clip = m_clip;
    const int frame = m_currentFrame;
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, clip, frame] {
        clip->readFrameMetadata(quint64(frame), [self, clip, frame](QVariantMap map, bool) {
            QMetaObject::invokeMethod(qApp, [self, clip, frame, map] {
                if (!self)
                    return;
                self->m_infoInFlight = false;
                if (self->m_floatingInfo && self->m_clip == clip)
                    self->m_preview->setInfo(ClipInfo::overlayHtml(QFileInfo(clip->path()).fileName(), self->m_infoClip,
                                                                   tr("Frame %1  %2").arg(frame).arg(self->timecode(frame)), map));
                if (self->m_infoPending)
                    self->refreshFloatingInfo();
            }, Qt::QueuedConnection);
        });
    });
}

/// The chosen size, except that a still picture in the picture-only view is never below half.
PreviewScale MainWindow::decodeScale() const
{
    return m_fullView && !isPlaying() && m_previewScale > PreviewScale::Half ? PreviewScale::Half : m_previewScale;
}

// ---- Exposure, temperature, tint and volume --------------------------------------------------

namespace {
/// A small panel of sliders that opens above its button. It remembers when it closed: pressing the button
/// closes it first, and that press shouldn't reopen it.
class ButtonPopup : public QFrame
{
public:
    explicit ButtonPopup(QPushButton *button) : QFrame(button->window(), Qt::Popup)
    {
        setFrameShape(QFrame::StyledPanel);
        connect(button, &QPushButton::pressed, this, [this] { m_opens = !m_closed.isValid() || m_closed.elapsed() >= 150; });
        connect(button, &QPushButton::clicked, this, [this, button] {
            if (!m_opens)
                return;
            adjustSize();
            const QRect screen = button->screen()->availableGeometry();
            const QPoint corner = button->mapToGlobal(QPoint(button->width(), 0));
            move(qBound(screen.left(), corner.x() - width(), qMax(screen.left(), screen.right() - width())), corner.y() - height() - 4);
            show();
            if (auto *slider = findChild<QSlider *>())
                slider->setFocus();
        });
    }

protected:
    void hideEvent(QHideEvent *event) override
    {
        m_closed.start();
        QFrame::hideEvent(event);
    }

private:
    QElapsedTimer m_closed;
    bool m_opens = true;
};

struct SliderRow { QSlider *slider; QLabel *value; QPushButton *reset; };

/// A title with its value, over a slider and Reset. `gradient` draws a strip in those colours under the slider.
SliderRow addSlider(QVBoxLayout *layout, QWidget *popup, const QString &title, const QString &resetText,
                    int low, int high, const QString &gradient = {})
{
    SliderRow made{new QSlider(Qt::Horizontal, popup), new QLabel(popup), new QPushButton(resetText, popup)};
    auto *top = new QHBoxLayout();
    top->addWidget(new QLabel(title, popup));
    top->addStretch(1);
    top->addWidget(made.value);
    layout->addLayout(top);

    made.slider->setRange(low, high);
    made.slider->setPageStep(10);
    made.slider->setMinimumWidth(240);
    made.slider->setAccessibleName(title);
    made.reset->setAutoDefault(false);
    auto *column = new QVBoxLayout();
    column->setSpacing(0);
    column->addWidget(made.slider);
    if (gradient.isEmpty()) {
        made.slider->setTickInterval(10);
        made.slider->setTickPosition(QSlider::TicksBelow);
    } else {
        auto *strip = new QFrame(popup);
        strip->setFixedHeight(3);
        strip->setStyleSheet(QStringLiteral("border: none; border-radius: 1px; "
                                            "background: qlineargradient(x1:0, y1:0, x2:1, y2:0, %1);").arg(gradient));
        column->addWidget(strip);
    }
    auto *row = new QHBoxLayout();
    row->addLayout(column, 1);
    row->addWidget(made.reset);
    layout->addLayout(row);
    QObject::connect(made.reset, &QPushButton::clicked, made.slider, [slider = made.slider] { slider->setValue(0); });
    return made;
}
}

/// The sliders under the sun button. Only the preview changes.
void MainWindow::buildExposurePopup()
{
    m_exposurePopup = new ButtonPopup(m_exposureButton);
    auto *layout = new QVBoxLayout(m_exposurePopup);
    const SliderRow exposure = addSlider(layout, m_exposurePopup, tr("Preview exposure"), tr("Reset"), -kMaxExposure * 10, kMaxExposure * 10);
    m_exposureSlider = exposure.slider;
    m_exposureValue = exposure.value;
    m_exposureReset = exposure.reset;
    const SliderRow warmth = addSlider(layout, m_exposurePopup, tr("Temperature"), tr("Reset"), -WhiteBalance::kMaxWarmth, WhiteBalance::kMaxWarmth,
                                       QStringLiteral("stop:0 #3b82f6, stop:1 #f59e0b"));
    m_warmthSlider = warmth.slider;
    m_warmthValue = warmth.value;
    m_warmthReset = warmth.reset;
    const SliderRow tint = addSlider(layout, m_exposurePopup, tr("Tint"), tr("Reset"), -WhiteBalance::kMaxTint, WhiteBalance::kMaxTint,
                                     QStringLiteral("stop:0 #22c55e, stop:1 #ec4899"));
    m_tintSlider = tint.slider;
    m_tintValue = tint.value;
    m_tintReset = tint.reset;
    m_balanceNote = new QLabel(tr("Temperature and tint are approximate for ProRes."), m_exposurePopup);
    layout->addWidget(m_balanceNote);
    layout->addWidget(makeKeepSettingsBox(m_exposurePopup));
    layout->addWidget(new QLabel(tr("Exported files are not changed."), m_exposurePopup));

    // The filmstrip follows once the slider is let go, or shortly after a click or key press.
    m_exposureSettle.setSingleShot(true);
    m_exposureSettle.setInterval(300);
    connect(&m_exposureSettle, &QTimer::timeout, this, &MainWindow::previewExposureSettled);
    connect(m_exposureSlider, &QSlider::valueChanged, this, [this](int tenths) { setPreviewExposure(tenths / 10.0f); });
    const auto changeBalance = [this] { setWhiteBalance({float(m_warmthSlider->value()), float(m_tintSlider->value())}); };
    connect(m_warmthSlider, &QSlider::valueChanged, this, changeBalance);
    connect(m_tintSlider, &QSlider::valueChanged, this, changeBalance);
    for (QSlider *slider : {m_exposureSlider, m_warmthSlider, m_tintSlider}) {
        connect(slider, &QSlider::valueChanged, this, [this, slider] {
            if (!slider->isSliderDown())
                m_exposureSettle.start();
        });
        connect(slider, &QSlider::sliderReleased, this, [this] { m_exposureSettle.start(); });
    }
    showPreviewExposure();
}

void MainWindow::setPreviewExposure(float stops)
{
    if (!m_clip || m_clip->previewExposure() == stops)
        return;
    m_clip->setPreviewExposure(stops);
    showPreviewExposure();
    requestFrame(m_currentFrame);
}

/// U and N keys: half a stop. The filmstrip follows once the key has been left alone for a moment.
void MainWindow::nudgePreviewExposure(bool up)
{
    if (!m_clip)
        return;
    const int tenths = qRound(m_clip->previewExposure() * 10) + (up ? 5 : -5);
    setPreviewExposure(float(qBound(-kMaxExposure * 10, tenths, kMaxExposure * 10)) / 10.0f);
    showViewerNote(m_exposureValue->text());
    m_exposureSettle.start();
}

/// Redraws the filmstrip at the exposure and white balance now set. Not done while the slider is moving.
void MainWindow::previewExposureSettled()
{
    if (m_clip) {
        const WhiteBalance balance = m_clip->previewWhiteBalance();
        Log::info(QStringLiteral("Preview exposure: %1 stops, temperature %2, tint %3")
                      .arg(double(m_clip->previewExposure()), 0, 'f', 1).arg(double(balance.warmth)).arg(double(balance.tint)));
    }
    generateThumbnails(true);
}

/// Shows the exposure and white balance now set, on the sun button and its sliders.
void MainWindow::showPreviewExposure()
{
    const int tenths = m_clip ? qRound(m_clip->previewExposure() * 10) : 0;
    const WhiteBalance balance = m_clip ? m_clip->previewWhiteBalance() : WhiteBalance();
    const QString value = signedText(tenths / 10.0, 1);
    m_exposureButton->setText(QStringLiteral("☀ %1").arg(value));
    m_exposureButton->setStyleSheet(tenths == 0 && balance.isNone() ? QString() : kAdjustedStyle);
    m_exposureValue->setText(tr("%1 stops").arg(value));
    m_exposureReset->setEnabled(tenths != 0);
    m_warmthValue->setText(warmthText());
    m_warmthReset->setEnabled(balance.warmth != 0);
    m_tintValue->setText(signedText(balance.tint));
    m_tintReset->setEnabled(balance.tint != 0);
    m_balanceNote->setVisible(m_clip && m_clip->format() == ClipFormat::ProRes);
    const QSignalBlocker blockers[]{QSignalBlocker(m_exposureSlider), QSignalBlocker(m_warmthSlider), QSignalBlocker(m_tintSlider)};
    m_exposureSlider->setValue(tenths);
    m_warmthSlider->setValue(qRound(balance.warmth));
    m_tintSlider->setValue(qRound(balance.tint));
}

void MainWindow::setWhiteBalance(const WhiteBalance &wanted)
{
    if (!m_clip)
        return;
    const WhiteBalance balance{qBound(-float(WhiteBalance::kMaxWarmth), wanted.warmth, float(WhiteBalance::kMaxWarmth)),
                               qBound(-float(WhiteBalance::kMaxTint), wanted.tint, float(WhiteBalance::kMaxTint))};
    if (balance == m_clip->previewWhiteBalance())
        return;
    m_clip->setPreviewWhiteBalance(balance);
    showPreviewExposure();
    requestFrame(m_currentFrame);
}

/// T and V keys, with Shift for tint.
void MainWindow::nudgeWhiteBalance(bool tint, bool up)
{
    WhiteBalance balance = m_clip->previewWhiteBalance();
    if (tint)
        balance.tint += up ? 5 : -5;
    else
        balance.warmth += up ? 10 : -10;
    setWhiteBalance(balance);
    // The sun button shows only the exposure, so say it in the normal window as well.
    showViewerNote(tint ? tr("Tint %1").arg(m_tintValue->text()) : tr("Temperature %1").arg(warmthText()), true);
    m_exposureSettle.start();
}

/// "+20", with the temperature it amounts to if the clip's own is known.
QString MainWindow::warmthText() const
{
    const WhiteBalance balance = m_clip ? m_clip->previewWhiteBalance() : WhiteBalance();
    const QString text = signedText(balance.warmth);
    return m_shotKelvin <= 0 ? text : text + QStringLiteral("  (%1 K)").arg(qRound(balance.kelvin(m_shotKelvin) / 50) * 50);
}

QString MainWindow::whiteBalanceText() const
{
    const WhiteBalance balance = m_clip->previewWhiteBalance();
    QStringList parts;
    if (balance.warmth != 0)
        parts << tr("Temperature %1").arg(warmthText());
    if (balance.tint != 0)
        parts << tr("Tint %1").arg(signedText(balance.tint));
    return parts.join(kSeparator);
}

/// The colour temperature a raw clip was shot at, from its first frame. ProRes doesn't have one.
void MainWindow::readShotKelvin()
{
    if (m_clip->format() == ClipFormat::ProRes)
        return;
    const QString key = m_clip->format() == ClipFormat::Braw ? QStringLiteral("processing_white_balance_kelvin")
                                                             : QStringLiteral("white_balance_kelvin");
    std::shared_ptr<Clip> clip = m_clip;
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, clip, key] {
        clip->readFrameMetadata(0, [self, clip, key](QVariantMap map, bool) {
            const float kelvin = map.value(key).toFloat();
            QMetaObject::invokeMethod(qApp, [self, clip, kelvin] {
                if (!self || self->m_clip != clip || kelvin <= 0)
                    return;
                self->m_shotKelvin = kelvin;
                self->showPreviewExposure();
            }, Qt::QueuedConnection);
        });
    });
}

/// The slider under the dB button. Only the preview changes.
void MainWindow::buildBoostPopup()
{
    auto *popup = new ButtonPopup(m_boostButton);
    auto *layout = new QVBoxLayout(popup);
    const SliderRow row = addSlider(layout, popup, tr("Preview volume"), tr("Reset"), SoundBoost::kMin, SoundBoost::kMax);
    m_boostSlider = row.slider;
    m_boostValue = row.value;
    m_boostReset = row.reset;
    m_boostSlider->setPageStep(3);
    layout->addWidget(makeKeepSettingsBox(popup));
    layout->addWidget(new QLabel(tr("Exported files are not changed."), popup));
    connect(m_boostSlider, &QSlider::valueChanged, this, &MainWindow::setSoundBoost);
}

void MainWindow::setSoundBoost(int decibels)
{
    if (!m_clip || !m_clip->hasAudio())
        return;
    m_soundBoost = qBound(SoundBoost::kMin, decibels, SoundBoost::kMax);
    showSoundBoost();
}

/// Y and B keys.
void MainWindow::nudgeSoundBoost(bool up)
{
    setSoundBoost(m_soundBoost + (up ? 3 : -3));
    showViewerNote(m_muted ? soundBoostText() + kSeparator + tr("Muted") : soundBoostText());
}

QString MainWindow::soundBoostText() const { return signedText(m_soundBoost) + QStringLiteral(" dB"); }

/// Puts the volume now set into effect: the player, the waveform, the button and its slider.
void MainWindow::showSoundBoost()
{
    if (m_audio)
        m_audio->setBoost(float(m_soundBoost));
    m_timeline->setWaveformBoost(float(m_soundBoost));
    m_boostButton->setText(soundBoostText());
    m_boostButton->setStyleSheet(m_soundBoost == 0 ? QString() : kAdjustedStyle);
    m_boostValue->setText(soundBoostText());
    m_boostReset->setEnabled(m_soundBoost != 0);
    const QSignalBlocker blocker(m_boostSlider);
    m_boostSlider->setValue(m_soundBoost);
}

/// Whether exposure, white balance and volume carry over to the next clip opened. The same option as in
/// the View menu.
QCheckBox *MainWindow::makeKeepSettingsBox(QWidget *parent)
{
    auto *box = new QCheckBox(tr("Keep Exposure, Colour and Volume for Next Clip"), parent);
    box->setChecked(m_keepsViewSettings);
    connect(box, &QCheckBox::toggled, this, &MainWindow::setKeepsViewSettings);
    m_keepSettingsBoxes << box;
    return box;
}

void MainWindow::setKeepsViewSettings(bool on)
{
    if (on == m_keepsViewSettings)
        return;
    m_keepsViewSettings = on;
    QSettings().setValue(QStringLiteral("preview/keepSettings"), on);
    m_keepSettingsAction->setChecked(on);
    for (QCheckBox *box : m_keepSettingsBoxes)
        box->setChecked(on);
}

// ---- Keep, discard and stars -----------------------------------------------------------------

/// Keep, Discard and five stars for the open clip, at the end of the row under the picture.
void MainWindow::buildRatingBar(WrappingRow *row)
{
    const auto add = [this](QLayout *to, const QString &tip) {
        auto *button = new QPushButton(this);
        button->setFlat(true);
        button->setCursor(Qt::PointingHandCursor);
        button->setToolTip(tip);
        to->addWidget(button);
        return button;
    };
    m_keepButton = add(row, tr("Mark this clip to keep (P). Press again to clear."));
    m_discardButton = add(row, tr("Mark this clip to discard (X). Press again to clear. The file is not deleted."));
    connect(m_keepButton, &QPushButton::clicked, this, [this] { toggleMark(ClipRating::Mark::Keep); });
    connect(m_discardButton, &QPushButton::clicked, this, [this] { toggleMark(ClipRating::Mark::Discard); });
    auto *stars = new QHBoxLayout();
    stars->setSpacing(0);
    row->addLayout(stars);
    for (int n = 1; n <= ClipRating::kMaxStars; n++) {
        QPushButton *star = add(stars, tr("Give this clip 1 to 5 stars (1–5). 0 clears them."));
        star->setAccessibleName(QStringLiteral("%1 %2").arg(tr("Stars")).arg(n));
        star->setFixedWidth(24);
        connect(star, &QPushButton::clicked, this, [this, n] { setStars(rating().stars == n ? 0 : n); });
        m_starButtons << star;
    }
}

/// P and X keys. The mark the clip already has is taken off again.
void MainWindow::toggleMark(ClipRating::Mark mark)
{
    ClipRating changed = rating();
    changed.mark = changed.mark == mark ? ClipRating::Mark::None : mark;
    setRating(changed);
}

/// 1 to 5 keys; 0 clears.
void MainWindow::setStars(int stars)
{
    ClipRating changed = rating();
    changed.stars = qBound(0, stars, ClipRating::kMaxStars);
    setRating(changed);
}

void MainWindow::setRating(const ClipRating &changed)
{
    if (!m_clip || m_ratingKey.isEmpty())
        return;
    QString error;
    const bool saved = m_ratings.set(changed, m_ratingKey, &error);
    showRating();
    if (saved) {
        showViewerNote(changed.isEmpty() ? tr("Mark and stars cleared") : changed.summary());
    } else {
        Log::error(QStringLiteral("Couldn't save the ratings: %1").arg(error));
        QMessageBox::warning(this, tr("DarnToc"), error);
    }
}

void MainWindow::showRating()
{
    const QString green = QStringLiteral("#22a34a"), red = QStringLiteral("#e5484d"), yellow = QStringLiteral("#eab308");
    const ClipRating now = rating();
    const bool keep = now.mark == ClipRating::Mark::Keep, discard = now.mark == ClipRating::Mark::Discard;
    const auto show = [](QPushButton *button, const QString &text, bool on, const QString &colour) {
        button->setText(text);
        button->setStyleSheet(on ? QStringLiteral("color: %1; font-weight: bold;").arg(colour) : QString());
    };
    show(m_keepButton, QStringLiteral("✓ ") + tr("Keep"), keep, green);
    show(m_discardButton, QStringLiteral("✕ ") + tr("Discard"), discard, red);
    for (int i = 0; i < m_starButtons.size(); i++)
        show(m_starButtons[i], i < now.stars ? QStringLiteral("★") : QStringLiteral("☆"), i < now.stars, yellow);

    // In the picture-only view, where the buttons are hidden, it's in the corner of the picture.
    QStringList badge;
    if (keep || discard)
        badge << QStringLiteral("<span style='color:%1'>%2</span>").arg(keep ? green : red, keep ? QStringLiteral("✓") : QStringLiteral("✕"));
    if (now.stars > 0)
        badge << QStringLiteral("<span style='color:%1'>%2</span>").arg(yellow, now.starsText());
    m_preview->setBadge(m_fullView ? badge.join(QStringLiteral("&nbsp;&nbsp;")) : QString());
}

/// File → Save Ratings List…: the rated clips in the open clip's folder, as a spreadsheet file.
void MainWindow::saveRatingsList()
{
    if (!m_clip || m_exporter->isRunning())
        return;
    stopPlayback();
    const QString path = m_clip->path();
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, path] {
        ClipFolder folder;
        const bool listed = ClipFolder::containing(path, &folder);
        QList<std::pair<QString, QString>> clips;
        for (const QString &clip : folder.clips)
            clips.append({QFileInfo(clip).fileName(), RatingLibrary::key(clip)});
        const QDir dir = QFileInfo(path).absoluteDir();
        QString name = dir.isRoot() ? QStorageInfo(dir).name() : dir.dirName();
        if (name.isEmpty())
            name = QStringLiteral("DarnToc");
        QMetaObject::invokeMethod(qApp, [self, path, listed, clips, name] {
            if (!self)
                return;
            if (!listed) {
                QMessageBox::warning(self, tr("DarnToc"), tr("Can't find %1. Is its drive connected?")
                                         .arg(QDir::toNativeSeparators(QFileInfo(path).absolutePath())));
                return;
            }
            const QString csv = self->m_ratings.csv(clips);
            if (csv.isEmpty()) {
                self->showViewerNote(tr("No clips in this folder have a mark or stars"), true);
                return;
            }
            // Documents, not the clip's own folder, which may be a camera card.
            const QString suggested = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
                                          .filePath(safeFileName(name) + QStringLiteral(".csv"));
            const QString destination = QFileDialog::getSaveFileName(self, tr("Save Ratings List…").remove(QChar(0x2026)), suggested,
                                                                     QStringLiteral("CSV (*.csv)"));
            if (destination.isEmpty() || !self)
                return;
            // The byte order mark tells Excel it's UTF-8, for names with accents.
            const QByteArray data = QByteArrayLiteral("\xEF\xBB\xBF") + csv.toUtf8();
            QSaveFile file(destination);
            if (file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit()) {
                Log::info(QStringLiteral("Ratings list saved: %1").arg(QFileInfo(destination).fileName()));
            } else {
                Log::error(QStringLiteral("Couldn't save the ratings list: %1").arg(file.errorString()));
                QMessageBox::warning(self, tr("DarnToc"), file.errorString());
            }
        }, Qt::QueuedConnection);
    });
}

// ---- Decoding --------------------------------------------------------------------------------

/// At most one decode in flight; the newest request wins.
void MainWindow::requestFrame(int frame)
{
    m_pendingFrame = frame;
    if (!m_isDecoding)
        decodeNext();
}

void MainWindow::decodeNext()
{
    if (!m_clip || m_pendingFrame < 0)
        return;
    const int frame = m_pendingFrame;
    m_pendingFrame = -1;
    m_isDecoding = true;

    std::shared_ptr<Clip> clip = m_clip;
    const PreviewScale scale = decodeScale();
    QPointer<MainWindow> self(this);
    auto timer = std::make_shared<QElapsedTimer>();
    timer->start();
    QThreadPool::globalInstance()->start([self, clip, frame, scale, timer] {
        clip->decodeFrame(quint64(frame), scale, [self, clip, frame, scale, timer](QImage image, QString error) {
            const qint64 ms = timer->elapsed();
            QMetaObject::invokeMethod(qApp, [self, clip, frame, scale, image, error, ms] {
                if (!self)
                    return;
                self->m_isDecoding = false;
                if (self->m_awaitingFirstFrame && self->m_clip == clip) {
                    self->m_awaitingFirstFrame = false;
                    Log::info(QStringLiteral("First preview frame %1 in %2 ms (scale %3, %4)")
                                  .arg(image.isNull() ? QStringLiteral("failed") : QStringLiteral("decoded"))
                                  .arg(ms).arg(int(scale)).arg(clip->pipelineName()));
                } else if (ms > 2000) {
                    Log::warning(QStringLiteral("Slow preview decode: frame %1 took %2 ms (scale %3)").arg(frame).arg(ms).arg(int(scale)));
                }
                if (!image.isNull() && self->m_clip == clip) {
                    self->m_preview->setImage(image);
                } else if (!error.isEmpty()) {
                    Log::error(QStringLiteral("Decode of frame %1 failed: %2").arg(frame).arg(error));
                    self->statusBar()->showMessage(error, 6000);
                }
                self->decodeNext();
            }, Qt::QueuedConnection);
        });
    });
}

/// Eighth-resolution frames spread across the clip, decoded one at a time in the background.
/// `keepingOld` leaves the current pictures up until each is replaced, so the strip doesn't blink.
void MainWindow::generateThumbnails(bool keepingOld)
{
    if (!m_clip || frameCount() <= 0)
        return;
    if (!keepingOld)
        m_timeline->setThumbnails(QVector<QImage>(kThumbnailCount));
    std::shared_ptr<Clip> clip = m_clip;
    std::shared_ptr<std::atomic<bool>> cancelled = m_backgroundCancel;
    // A new look regenerates them: tell any earlier run (same clip) to stop.
    static std::shared_ptr<std::atomic<bool>> previousRun;
    if (previousRun)
        previousRun->store(true);
    auto run = std::make_shared<std::atomic<bool>>(false);
    previousRun = run;

    const int total = frameCount();
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, clip, cancelled, run, total] {
        for (int i = 0; i < kThumbnailCount; i++) {
            if (cancelled->load() || run->load())
                return;
            const int frame = qMin(int((i + 0.5) / kThumbnailCount * total), total - 1);
            std::promise<QImage> promise;
            std::future<QImage> result = promise.get_future();
            clip->decodeFrame(quint64(frame), PreviewScale::Eighth,
                              [&promise](QImage image, QString) { promise.set_value(image); });
            const QImage image = result.get();
            if (image.isNull())
                continue;
            QMetaObject::invokeMethod(qApp, [self, clip, cancelled, run, i, image] {
                if (self && self->m_clip == clip && !cancelled->load() && !run->load())
                    self->m_timeline->setThumbnail(i, image);
            }, Qt::QueuedConnection);
        }
    });
}

void MainWindow::generateWaveform()
{
    if (!m_clip || !m_clip->hasAudio() || m_clip->audioSampleCount() == 0 || frameCount() <= 0)
        return;
    std::shared_ptr<Clip> clip = m_clip;
    std::shared_ptr<std::atomic<bool>> cancelled = m_backgroundCancel;
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, clip, cancelled] {
        Waveform::scan(clip, kWaveformBins, cancelled, [self, clip, cancelled](const QVector<float> &peaks) {
            QMetaObject::invokeMethod(qApp, [self, clip, cancelled, peaks] {
                if (self && self->m_clip == clip && !cancelled->load())
                    self->m_timeline->setWaveform(peaks);
            }, Qt::QueuedConnection);
        });
    });
}

QString MainWindow::timecode(int frame)
{
    if (!m_clip)
        return QStringLiteral("--:--:--:--");
    auto it = m_timecodeCache.constFind(frame);
    if (it != m_timecodeCache.constEnd())
        return *it;
    QString tc = m_clip->timecodeForFrame(quint64(frame));
    if (tc.isEmpty())
        tc = QStringLiteral("--:--:--:--");
    if (m_timecodeCache.size() >= 5000)
        m_timecodeCache.clear();
    m_timecodeCache.insert(frame, tc);
    return tc;
}

// ---- Clip info -------------------------------------------------------------------------------

void MainWindow::showClipInfo()
{
    if (!m_clip)
        return;
    auto *dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Clip Info — %1").arg(QFileInfo(m_clip->path()).fileName()));
    auto *layout = new QVBoxLayout(dialog);
    auto *tree = new QTreeWidget(dialog);
    tree->setColumnCount(2);
    tree->setHeaderLabels({tr("Key"), tr("Value")});
    tree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    layout->addWidget(tree);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    layout->addWidget(buttons);

    const auto addSection = [tree](const QString &title, const QVariantMap &map) {
        auto *section = new QTreeWidgetItem(tree, {title});
        for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
            QString value = it.value().toString();
            if (it.value().typeId() == QMetaType::QVariantList) {
                QStringList parts;
                for (const QVariant &v : it.value().toList())
                    parts << v.toString();
                value = parts.join(QStringLiteral(", "));
            }
            new QTreeWidgetItem(section, {it.key(), value});
        }
        section->setExpanded(true);
    };

    QVariantMap general{{tr("File"), QDir::toNativeSeparators(m_clip->path())},
                        {tr("Decode"), m_clip->pipelineName()},
                        {tr("LUT mode"), m_clip->lutMode()},
                        {tr("Rec.709 preview"), m_clip->canPreviewRec709() ? m_clip->rec709Description() : tr("not available")},
                        {tr("Sidecar"), m_clip->hasSidecar() ? tr("yes") : tr("no")}};
    if (m_clip->hasAudio())
        general.insert(tr("Audio"), m_clip->audioBitDepth() > 0
                                        ? tr("%1 ch, %2 Hz, %3-bit").arg(m_clip->audioChannelCount())
                                              .arg(m_clip->audioSampleRate()).arg(m_clip->audioBitDepth())
                                        : tr("%1 ch, %2 Hz").arg(m_clip->audioChannelCount()).arg(m_clip->audioSampleRate()));
    addSection(tr("DarnToc"), general);
    addSection(tr("Clip"), m_clip->clipMetadata());

    QPointer<QTreeWidget> treeGuard(tree);
    std::shared_ptr<Clip> clip = m_clip;
    const int frame = m_currentFrame;
    const QString title = tr("Frame %1").arg(frame);
    QThreadPool::globalInstance()->start([clip, frame, treeGuard, title, addSection] {
        clip->readFrameMetadata(quint64(frame), [treeGuard, title, addSection](QVariantMap map, bool ok) {
            QMetaObject::invokeMethod(qApp, [treeGuard, title, map, ok, addSection] {
                if (treeGuard && ok)
                    addSection(title, map);
            }, Qt::QueuedConnection);
        });
    });

    dialog->resize(640, 720);
    dialog->show();
}

// ---- Export ----------------------------------------------------------------------------------

void MainWindow::presentExportDialog()
{
    if (!m_clip || m_exporter->isRunning())
        return;
    stopPlayback();
    const ClipFormat format = m_clip->format();
    const bool isFolder = format == ClipFormat::CinemaDng;
    QString suggested = QFileInfo(m_clip->path()).dir().filePath(Clip::fileName(defaultLabel(m_inFrame, m_outFrame), format));
    // A CinemaDNG trim becomes a new folder. It never replaces anything, so there's nothing to ask about.
    // Given a folder that exists, the dialog would open it rather than suggest its name.
    if (isFolder)
        suggested = Exporter::freePath(suggested, true);
    const QString destination = QFileDialog::getSaveFileName(this, tr("Export Trimmed Clip"), suggested,
        isFolder ? tr("CinemaDNG folder (*)") : format == ClipFormat::ProRes ? tr("ProRes (*.mov)") : tr("Blackmagic RAW (*.braw)"),
        nullptr, isFolder ? QFileDialog::DontConfirmOverwrite : QFileDialog::Options());
    if (destination.isEmpty())
        return;

    ExportJob job;
    job.sourcePath = m_clip->path();
    job.startFrame = m_inFrame;
    job.frameCount = m_outFrame - m_inFrame + 1;
    job.sourceFrameCount = frameCount();
    job.destination = destination;
    job.overwrite = true;   // the save dialog already asked
    job.fileDate = FileDateFixes::date(m_clip->path());

    const qint64 needed = Exporter::spaceNeeded(Exporter::expectedBytes(job));
    const qint64 free = Exporter::freeBytes(QFileInfo(destination).absolutePath());
    if (free >= 0 && needed > free) {
        QMessageBox::warning(this, tr("DarnToc"),
            tr("Not enough space for this export. It needs about %1, and only %2 is free on that drive.")
                .arg(Exporter::gigabytes(needed), Exporter::gigabytes(free)));
        return;
    }

    startExport({job});
}

void MainWindow::startExport(const QList<ExportJob> &jobs)
{
    stopPlayback();
    m_exportDialog = new ExportProgressDialog(m_exporter, this);
    m_exportDialog->show();
    m_exporter->run(jobs);
    updateControls();
}

void MainWindow::onExportFinished(const QString &summary, const QStringList &failures, const QStringList &saved)
{
    if (m_exportDialog) {
        m_exportDialog->hide();
        m_exportDialog->deleteLater();
        m_exportDialog = nullptr;
    }
    updateControls();
    if (!summary.isEmpty())
        statusBar()->showMessage(summary, 15000);
    if (!failures.isEmpty())
        QMessageBox::warning(this, tr("DarnToc"),
                             tr("These exports failed and nothing was saved for them:") + QStringLiteral("\n\n") + failures.join(QLatin1Char('\n')));
    if (!saved.isEmpty())
        QProcess::startDetached(QStringLiteral("explorer.exe"),
                                {QStringLiteral("/select,"), QDir::toNativeSeparators(saved.last())});
}

// ---- Window ----------------------------------------------------------------------------------

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    for (const QUrl &url : event->mimeData()->urls()) {
        if (url.isLocalFile() && Clip::canOpen(url.toLocalFile())) {
            event->acceptProposedAction();
            return;
        }
    }
}

void MainWindow::dropEvent(QDropEvent *event)
{
    for (const QUrl &url : event->mimeData()->urls()) {
        if (url.isLocalFile() && Clip::canOpen(url.toLocalFile())) {
            openClip(url.toLocalFile());
            return;
        }
    }
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_exporter->isRunning()) {
        if (QMessageBox::question(this, tr("DarnToc"), tr("An export is running. Cancel it and quit?"))
            != QMessageBox::Yes) {
            event->ignore();
            return;
        }
        m_exporter->cancel();
    }
    stopPlayback();
    setFullView(false);   // so the normal window's place and queue are what's remembered
    QSettings settings;
    settings.setValue(QStringLiteral("window/geometry"), saveGeometry());
    settings.setValue(QStringLiteral("window/queueVisible"), m_queueDock->isVisible());
    event->accept();
}

// ---- Menus and queue dock --------------------------------------------------------------------

void MainWindow::buildMenus()
{
    QMenu *file = menuBar()->addMenu(tr("&File"));
    file->addAction(tr("&Open…"), QKeySequence::Open, this, &MainWindow::presentOpenDialog);
    // The keys are handled in keyPressEvent, so they work in the picture-only view too, where there's no menu.
    m_folderActions << file->addAction(tr("Next Clip") + QStringLiteral("\tCtrl+→"), this, [this] { openAdjacentClip(true); })
                    << file->addAction(tr("Previous Clip") + QStringLiteral("\tCtrl+←"), this, [this] { openAdjacentClip(false); });
    file->addSeparator();
    m_folderActions << file->addAction(tr("Save Ratings List…"), this, &MainWindow::saveRatingsList);
    file->addSeparator();
    file->addAction(tr("&Export Trim…"), QKeySequence(QStringLiteral("Ctrl+E")), this, &MainWindow::presentExportDialog);
    file->addSeparator();
    file->addAction(tr("E&xit"), QKeySequence::Quit, this, &QWidget::close);

    QMenu *clip = menuBar()->addMenu(tr("&Clip"));
    clip->addAction(tr("Clip &Info"), QKeySequence(QStringLiteral("Ctrl+I")), this, &MainWindow::showClipInfo);
    clip->addAction(tr("&Go to Frame or Timecode…"), QKeySequence(QStringLiteral("Ctrl+G")), this,
                    [this] { openEntry(EntryTarget::Playhead); });
    clip->addAction(tr("&Add Range to Queue\tA"), this, &MainWindow::addCurrentRangeToQueue);

    QMenu *view = menuBar()->addMenu(tr("&View"));
    m_fullViewAction = view->addAction(tr("&Picture Only") + QStringLiteral("\tF"), this, [this] { setFullView(!m_fullView); });
    m_fullViewAction->setEnabled(false);
    m_keepSettingsAction = view->addAction(tr("Keep Exposure, Colour and Volume for Next Clip"));
    m_keepSettingsAction->setCheckable(true);
    m_keepSettingsAction->setChecked(m_keepsViewSettings);
    connect(m_keepSettingsAction, &QAction::toggled, this, &MainWindow::setKeepsViewSettings);
    view->addSeparator();
    QAction *toggle = m_queueDock->toggleViewAction();
    toggle->setText(tr("Export &Queue"));
    toggle->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+E")));
    view->addAction(toggle);
    m_queueLeftAction = view->addAction(tr("Export Queue on &Left"));
    m_queueLeftAction->setCheckable(true);
    m_queueLeftAction->setToolTip(tr("Put the export queue on the left of the window (handy for left-handers)"));
    m_queueLeftAction->setChecked(QSettings().value(QStringLiteral("queue/onLeft"), false).toBool());
    connect(m_queueLeftAction, &QAction::toggled, this, [this](bool left) {
        QSettings().setValue(QStringLiteral("queue/onLeft"), left);
        placeQueueDock(left);
    });
    placeQueueDock(m_queueLeftAction->isChecked());

    // Language: takes effect on the next start (Windows has no per-app language setting, unlike macOS).
    view->addSeparator();
    QMenu *languageMenu = view->addMenu(tr("&Language"));
    auto *group = new QActionGroup(languageMenu);
    const QString chosen = Translation::chosenLanguage();
    QList<std::pair<QString, QString>> choices{{QString(), tr("Same as Windows")}};
    choices += Translation::available();
    for (const auto &[code, name] : choices) {
        QAction *action = languageMenu->addAction(name);
        action->setCheckable(true);
        action->setChecked(code == chosen);
        group->addAction(action);
        const QString c = code;
        connect(action, &QAction::triggered, this, [this, c] {
            if (c == Translation::chosenLanguage())
                return;
            Translation::setChosenLanguage(c);
            Log::info(QStringLiteral("Language set to %1").arg(c.isEmpty() ? QStringLiteral("Windows default") : c));
            QMessageBox::information(this, tr("Language"), tr("DarnToc will use the new language the next time it starts."));
        });
        if (code.isEmpty())
            languageMenu->addSeparator();
    }

    QMenu *help = menuBar()->addMenu(tr("&Help"));
    help->addAction(tr("DarnToc &Help"), QKeySequence::HelpContents, this, [this] { HelpWindow::showHelp(this); });
    help->addSeparator();
    help->addAction(tr("Send &Error Report…"), this, [this] { ErrorReport::send(this); });
    help->addAction(tr("Show &Log File"), this, [] { ErrorReport::revealLog(); });
    help->addSeparator();
    help->addAction(tr("&About DarnToc"), this, [this] {
        QMessageBox::about(this, tr("About DarnToc"),
            QStringLiteral("<h3>DarnToc %1</h3><p>%2</p><p>© 2026–2027 Andrew Rees</p><p><small>%3</small></p>").arg(
                QApplication::applicationVersion(),
                tr("Lossless trims for Blackmagic RAW, ProRes and CinemaDNG.").toHtmlEscaped(),
                tr("This application uses the Blackmagic RAW SDK. Blackmagic RAW SDK and its API libraries © Blackmagic Design Pty. Ltd. "
                   "All rights reserved. Blackmagic Design, Blackmagic and Blackmagic RAW are trademarks of Blackmagic Design Pty. Ltd. "
                   "DarnToc is not made, endorsed or supported by Blackmagic Design.").toHtmlEscaped()
                + QStringLiteral(" ") + tr("ProRes is a trademark of Apple Inc.").toHtmlEscaped()
                + QStringLiteral("<br><br>") + tr("ProRes support uses FFmpeg (LGPL), see the Licences folder.").toHtmlEscaped()));
    });
}

void MainWindow::buildQueueDock()
{
    m_queuePanel = new QueuePanel(this);
    m_queueDock = new QDockWidget(tr("Export Queue"), this);
    m_queueDock->setObjectName(QStringLiteral("queueDock"));
    m_queueDock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    m_queueDock->setFeatures(QDockWidget::DockWidgetClosable);
    m_queueDock->setTitleBarWidget(new QWidget(m_queueDock));   // the panel has its own header
    m_queueDock->setWidget(m_queuePanel);
    m_queueDock->setFocusPolicy(Qt::NoFocus);
    addDockWidget(Qt::RightDockWidgetArea, m_queueDock);
    m_queueDock->setVisible(QSettings().value(QStringLiteral("window/queueVisible"), false).toBool());

    connect(m_queueDock, &QDockWidget::visibilityChanged, this, [this] {
        m_queueButton->setChecked(m_queueDock->isVisible());
        if (m_queueDock->isVisible())
            QTimer::singleShot(0, this, &MainWindow::keepOnScreen);   // once the window has made room for it
    });
    connect(m_queueButton, &QPushButton::clicked, this, [this](bool on) { m_queueDock->setVisible(on); });

    connect(m_queuePanel, &QueuePanel::addRequested, this, &MainWindow::addCurrentRangeToQueue);
    connect(m_queuePanel, &QueuePanel::exportRequested, this, &MainWindow::exportQueue);
    connect(m_queuePanel, &QueuePanel::removeExportedRequested, this, &MainWindow::clearExportedFromQueue);
    connect(m_queuePanel, &QueuePanel::clearRequested, this, &MainWindow::clearQueue);
    connect(m_queuePanel, &QueuePanel::showRequested, this, &MainWindow::loadQueueItem);
    connect(m_queuePanel, &QueuePanel::renameRequested, this, &MainWindow::renameQueueItem);
    connect(m_queuePanel, &QueuePanel::removeRequested, this, &MainWindow::removeQueueItem);
}

void MainWindow::placeQueueDock(bool left)
{
    const bool visible = !m_queueDock->isHidden();
    removeDockWidget(m_queueDock);
    addDockWidget(left ? Qt::LeftDockWidgetArea : Qt::RightDockWidgetArea, m_queueDock);
    m_queueDock->setVisible(visible);
}

/// A small window has to grow when the queue opens. Near the edge of the screen it would grow off it.
void MainWindow::keepOnScreen()
{
    if (m_fullView || isMaximized() || isMinimized() || isFullScreen() || width() > minimumSizeHint().width())
        return;
    const QRect space = screen()->availableGeometry(), frame = frameGeometry();
    const int left = qMax(space.left(), qMin(frame.left(), space.right() + 1 - frame.width()));
    const int top = qMax(space.top(), qMin(frame.top(), space.bottom() + 1 - frame.height()));
    move(left, top);
}

// ---- Queue -----------------------------------------------------------------------------------

int MainWindow::pendingQueueCount() const
{
    int n = 0;
    for (const QueueItem &item : m_queue)
        if (!item.exported)
            n++;
    return n;
}

QString MainWindow::defaultLabel(int in, int out) const
{
    QString stem;
    if (m_clip) {
        const QFileInfo source(m_clip->path());
        stem = m_clip->format() == ClipFormat::CinemaDng ? source.fileName() : source.completeBaseName();   // a folder's dots are its name
    }
    if (stem.isEmpty())   // or frames right at the top of a card
        stem = QStringLiteral("clip");
    return QStringLiteral("%1_%2-%3").arg(stem).arg(in).arg(out);
}

void MainWindow::queueChanged()
{
    QueueStore::save(m_queue);
    m_queueButton->setText(tr("Export Queue (%1)").arg(pendingQueueCount()));
    QVector<std::pair<int, int>> ranges;
    if (m_clip)
        for (const QueueItem &item : m_queue)
            if (item.sourcePath.compare(m_clip->path(), Qt::CaseInsensitive) == 0)
                ranges.append({item.inFrame, item.outFrame});
    m_timeline->setQueuedRanges(ranges);
    updateControls();
}

/// Adds the current In/Out as a queue item (ignores exact duplicates).
void MainWindow::addCurrentRangeToQueue()
{
    if (!m_clip)
        return;
    if (m_fullView)
        m_queueBeforeFullView = true;   // it's there when the view closes
    else
        m_queueDock->show();
    for (const QueueItem &item : m_queue)
        if (item.sourcePath.compare(m_clip->path(), Qt::CaseInsensitive) == 0 && item.inFrame == m_inFrame && item.outFrame == m_outFrame)
            return;
    QueueItem item;
    item.sourcePath = m_clip->path();
    item.sourceFrameCount = frameCount();
    item.frameRate = m_clip->frameRate();
    item.inFrame = m_inFrame;
    item.outFrame = m_outFrame;
    item.label = defaultLabel(m_inFrame, m_outFrame);
    item.inTimecode = timecode(m_inFrame);
    item.outTimecode = timecode(m_outFrame);
    m_queue.append(item);
    queueChanged();
}

void MainWindow::removeQueueItem(const QUuid &id)
{
    m_queue.removeIf([&](const QueueItem &item) { return item.id == id; });
    queueChanged();
}

void MainWindow::renameQueueItem(const QUuid &id)
{
    for (QueueItem &item : m_queue) {
        if (item.id != id)
            continue;
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Rename Range"),
            tr("This becomes the exported clip's name."), QLineEdit::Normal, item.label, &ok);
        if (ok && !name.trimmed().isEmpty()) {
            item.label = name.trimmed();
            queueChanged();
        }
        return;
    }
}

/// Opens the item's clip if needed and restores its In/Out.
void MainWindow::loadQueueItem(const QUuid &id)
{
    const auto it = std::find_if(m_queue.cbegin(), m_queue.cend(), [&](const QueueItem &i) { return i.id == id; });
    if (it == m_queue.cend())
        return;
    const QueueItem item = *it;
    QPointer<MainWindow> self(this);
    const auto applyRange = [self, item] {
        if (!self || !self->m_clip || self->m_clip->path().compare(item.sourcePath, Qt::CaseInsensitive) != 0)
            return;
        self->stopPlayback();
        self->m_outFrame = qMin(item.outFrame, self->lastFrame());
        self->m_inFrame = qMin(item.inFrame, self->m_outFrame);
        self->seek(self->m_inFrame);
        self->updateLabels();
    };
    if (m_clip && m_clip->path().compare(item.sourcePath, Qt::CaseInsensitive) == 0) {
        applyRange();
        return;
    }
    if (!QFileInfo::exists(item.sourcePath)) {
        QMessageBox::warning(this, tr("DarnToc"), tr("Can't find %1. Is its drive connected?").arg(item.sourceName()));
        return;
    }
    openClip(item.sourcePath, applyRange);
}

void MainWindow::clearQueue()
{
    if (m_queue.isEmpty())
        return;
    if (QMessageBox::question(this, tr("Clear All"), tr("Remove every range from the queue? The clips themselves are untouched."))
        != QMessageBox::Yes)
        return;
    m_queue.clear();
    queueChanged();
}

void MainWindow::clearExportedFromQueue()
{
    m_queue.removeIf([](const QueueItem &item) { return item.exported; });
    queueChanged();
}

/// Exports every not-yet-exported queue item into one folder, named by its label.
void MainWindow::exportQueue()
{
    if (m_exporter->isRunning())
        return;
    QList<QueueItem> items;
    for (const QueueItem &item : m_queue)
        if (!item.exported)
            items << item;
    if (items.isEmpty())
        return;
    stopPlayback();

    QStringList missing;
    for (const QueueItem &item : items)
        if (!QFileInfo::exists(item.sourcePath) && !missing.contains(item.sourceName()))
            missing << item.sourceName();
    if (!missing.isEmpty()) {
        missing.sort();
        QMessageBox::warning(this, tr("DarnToc"), tr("These source clips can't be found (is the drive connected?):")
                                                      + QStringLiteral("\n\n") + missing.join(QLatin1Char('\n')));
        return;
    }

    for (;;) {
        const QString folder = QFileDialog::getExistingDirectory(this,
            items.size() == 1 ? tr("Choose a folder for the trimmed clip. Existing files are never overwritten.")
                              : tr("Choose a folder for %1 trimmed clips. Existing files are never overwritten.").arg(items.size()),
            QFileInfo(items.first().sourcePath).absolutePath());
        if (folder.isEmpty())
            return;

        // Too big for the drive? Untick entries until it fits, or pick another folder.
        qint64 total = 0;
        for (const QueueItem &item : items)
            total += item.expectedBytes();
        const qint64 free = Exporter::freeBytes(folder);
        if (free >= 0 && Exporter::spaceNeeded(total) > free) {
            SpaceCheckDialog check(folder, free, items, this);
            if (check.exec() == QDialog::Accepted) {
                runQueueExport(check.includedItems(), folder);
                return;
            }
            if (check.chooseAnotherFolder())
                continue;
            return;
        }
        runQueueExport(items, folder);
        return;
    }
}

void MainWindow::runQueueExport(const QList<QueueItem> &items, const QString &folder)
{
    QList<ExportJob> jobs;
    for (const QueueItem &item : items) {
        ExportJob job;
        job.sourcePath = item.sourcePath;
        job.startFrame = item.inFrame;
        job.frameCount = item.frameCount();
        job.sourceFrameCount = item.sourceFrameCount;
        job.destination = QDir(folder).filePath(Clip::fileName(safeFileName(item.label), Clip::formatOf(item.sourcePath)));
        job.overwrite = false;
        job.queueItemId = item.id;
        job.fileDate = FileDateFixes::date(item.sourcePath);
        jobs << job;
    }
    startExport(jobs);
}

// ---- Typed positions -------------------------------------------------------------------------

void MainWindow::openEntry(EntryTarget target)
{
    if (!m_clip)
        return;
    stopPlayback();
    const int prefill = target == EntryTarget::InPoint ? m_inFrame : target == EntryTarget::OutPoint ? m_outFrame : m_currentFrame;
    const QString title = target == EntryTarget::InPoint ? tr("Set In") : target == EntryTarget::OutPoint ? tr("Set Out") : tr("Go To");
    bool ok = false;
    const QString text = QInputDialog::getText(this, title,
        tr("Frame number (405), timecode (06:40:18:05), or offset from the playhead (+5, -10):"),
        QLineEdit::Normal, QString::number(prefill), &ok);
    if (ok && !text.trimmed().isEmpty())
        applyEntry(text, target);
}

bool MainWindow::applyEntry(const QString &text, EntryTarget target)
{
    bool ok = false;
    const int frame = frameFromText(text, &ok);
    if (!ok) {
        flashError(tr("\"%1\" isn't a frame number, timecode or +/- offset.").arg(text.trimmed()));
        return false;
    }
    if (frame < 0 || frame > lastFrame()) {
        flashError(tr("Frame %1 is outside this clip (0–%2).").arg(frame).arg(lastFrame()));
        return false;
    }
    stopPlayback();
    switch (target) {
    case EntryTarget::Playhead: seek(frame); break;
    case EntryTarget::InPoint:  seek(frame); setIn(); break;
    case EntryTarget::OutPoint: seek(frame); setOut(); break;
    }
    return true;
}

int MainWindow::frameFromText(const QString &input, bool *ok)
{
    *ok = false;
    QString t = input.trimmed();
    t.replace(QChar(0x2212), QLatin1Char('-'));   // typographic minus
    if (t.isEmpty())
        return 0;
    if (t.startsWith(QLatin1Char('+')) || t.startsWith(QLatin1Char('-'))) {
        bool numeric = false;
        const int d = t.mid(1).toInt(&numeric);
        if (numeric) {
            *ok = true;
            return m_currentFrame + (t.startsWith(QLatin1Char('+')) ? d : -d);
        }
    }
    bool numeric = false;
    const int n = t.toInt(&numeric);
    if (numeric) {
        *ok = true;
        return n;
    }
    const int fps = qMax(int(qRound(m_clip ? double(m_clip->frameRate()) : 25.0)), 1);
    const auto timecodeFrames = [fps](const QString &tc, bool *valid) {
        const QStringList parts = tc.split(QRegularExpression(QStringLiteral("[:;.]")), Qt::SkipEmptyParts);
        *valid = parts.size() == 4;
        int values[4] = {};
        for (int i = 0; *valid && i < 4; i++)
            values[i] = parts[i].toInt(valid);
        return ((values[0] * 60 + values[1]) * 60 + values[2]) * fps + values[3];
    };
    bool typedOk = false, startOk = false;
    const int typed = timecodeFrames(t, &typedOk);
    const int start = timecodeFrames(timecode(0), &startOk);
    if (!typedOk || !startOk)
        return 0;
    *ok = true;
    return typed - start;
}

void MainWindow::flashError(const QString &message)
{
    statusBar()->showMessage(message, 4000);
    showViewerNote(message);   // the status bar is hidden in the picture-only view
    QApplication::beep();
}

// ---- File date in the future -----------------------------------------------------------------

/// If the clip's file date is later than this PC's clock, offers to correct it for the original
/// file and/or the trims exported from it. Only file system dates change, never the clip's contents.
void MainWindow::offerFileDateFix(const QString &path)
{
    const FileDates::Dates dates = FileDates::read(path);
    const QString name = QFileInfo(path).fileName();
    Log::info(QStringLiteral("File dates of %1: created %2, modified %3").arg(name,
        dates.created.isValid() ? dates.created.toString(Qt::ISODate) : QStringLiteral("none"),
        dates.modified.isValid() ? dates.modified.toString(Qt::ISODate) : QStringLiteral("none")));
    const QString key = path.toLower();
    if (m_fileDateAsked.contains(key) || FileDateFixes::date(path).isValid())
        return;
    const QDateTime future = FileDates::futureDate(path);
    if (!future.isValid())
        return;
    m_fileDateAsked.insert(key);
    Log::info(QStringLiteral("%1 has a file date in the future: %2").arg(name, future.toString(Qt::ISODate)));

    FileDateDialog dialog(name, future, this);
    if (dialog.exec() != QDialog::Accepted || (!dialog.fixOriginal() && !dialog.fixTrims())) {
        Log::info(QStringLiteral("File date not corrected for %1").arg(name));
        return;
    }
    const QDateTime date = dialog.date();
    if (dialog.fixOriginal()) {
        QString error;
        if (FileDates::correct(path, date, &error)) {
            Log::info(QStringLiteral("Corrected file date of %1 to %2").arg(name, date.toString(Qt::ISODate)));
        } else {
            Log::error(QStringLiteral("Couldn't correct file date of %1: %2").arg(name, error));
            QMessageBox::warning(this, tr("DarnToc"), tr("Couldn't change the file date of %1: %2").arg(name, error));
        }
    }
    if (dialog.fixTrims()) {
        FileDateFixes::remember(date, path);
        Log::info(QStringLiteral("Trims from %1 will be dated %2").arg(name, date.toString(Qt::ISODate)));
    }
}
