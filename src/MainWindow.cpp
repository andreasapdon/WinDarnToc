#include "MainWindow.h"

#include "AudioPlayer.h"
#include "ClipFolder.h"
#include "ClipInfo.h"
#include "Diagnostics.h"
#include "Dialogs.h"
#include "FileDates.h"
#include "HelpWindow.h"
#include "Translation.h"
#include "Exporter.h"
#include "Log.h"
#include "PreviewWidget.h"
#include "QueuePanel.h"
#include "SoundBoost.h"
#include "TimelineWidget.h"
#include "Waveform.h"
#include "braw/BrawClip.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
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
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QSettings>
#include <QSlider>
#include <QStatusBar>
#include <QThreadPool>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <future>
#include <tuple>

#include <windows.h>
#include <dwmapi.h>

namespace {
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

/// "+20", "−5" or "0"
QString signedText(int value)
{
    if (value == 0)
        return QStringLiteral("0");
    return (value > 0 ? QStringLiteral("+") : QStringLiteral("−")) + QString::number(std::abs(value));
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
    setAcceptDrops(true);
    setFocusPolicy(Qt::StrongFocus);
    updateControls();
    resize(1100, 780);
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

    // Whether exposure, white balance and volume carry over to the next clip opened. In the View menu, and
    // as a tick box under the sun and dB buttons.
    m_keepSettingsAction = new QAction(tr("Keep Exposure, Colour and Volume for Next Clip"), this);
    m_keepSettingsAction->setCheckable(true);
    m_keepSettingsAction->setChecked(QSettings().value(QStringLiteral("preview/keepSettings"), false).toBool());
    connect(m_keepSettingsAction, &QAction::toggled, this,
            [](bool on) { QSettings().setValue(QStringLiteral("preview/keepSettings"), on); });

    auto *central = new QWidget(this);
    auto *layout = new QVBoxLayout(central);
    layout->setContentsMargins(10, 8, 10, 6);
    layout->setSpacing(8);

    // Top bar
    // Bars are widgets of their own, so the picture-only view can hide them.
    const auto addBar = [central, layout] {
        auto *bar = new QWidget(central);
        auto *row = new QHBoxLayout(bar);
        row->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(bar);
        return std::pair(bar, row);
    };
    QHBoxLayout *top = nullptr;
    std::tie(m_topBar, top) = addBar();
    auto *openButton = new QPushButton(tr("Open…"), central);
    openButton->setToolTip(tr("Open a .braw or ProRes .mov clip (Ctrl+O). You can also drag one onto the window."));
    connect(openButton, &QPushButton::clicked, this, &MainWindow::presentOpenDialog);
    const auto clipStepButton = [this](const QString &arrow, const QString &name, const QString &tip, bool forward) {
        auto *button = new QToolButton(this);
        button->setText(arrow);
        button->setAccessibleName(name);
        button->setToolTip(tip);
        button->setAutoRaise(true);
        connect(button, &QToolButton::clicked, this, [this, forward] { openAdjacentClip(forward); });
        return button;
    };
    m_previousClipButton = clipStepButton(QStringLiteral("❮"), tr("Previous Clip"), tr("Open the previous clip in this folder (Ctrl+←)"), false);
    m_nextClipButton = clipStepButton(QStringLiteral("❯"), tr("Next Clip"), tr("Open the next clip in this folder (Ctrl+→)"), true);
    m_clipLabel = new QLabel(central);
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
    top->addWidget(m_clipLabel, 1);
    top->addWidget(m_infoButton);
    top->addWidget(m_addQueueButton);
    top->addWidget(m_queueButton);

    m_preview = new PreviewWidget(central);
    m_preview->setPlaceholder(tr("Open a Blackmagic RAW or ProRes clip (Ctrl+O), or drop one here."));
    layout->addWidget(m_preview, 1);

    m_timeline = new TimelineWidget(central);
    connect(m_timeline, &TimelineWidget::scrubbed, this, [this](int f) { stopPlayback(); seek(f); });
    connect(m_timeline, &TimelineWidget::inDragged, this, [this](int f) { stopPlayback(); dragIn(f); });
    connect(m_timeline, &TimelineWidget::outDragged, this, [this](int f) { stopPlayback(); dragOut(f); });
    layout->addWidget(m_timeline);

    // Transport and actions
    QHBoxLayout *controls = nullptr;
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
    controls->addWidget(m_muteButton);
    m_boostButton = new QPushButton(central);
    m_boostButton->setFlat(true);
    m_boostButton->setAccessibleName(tr("Preview volume"));
    m_boostButton->setToolTip(tr("Make the preview louder or quieter (Y / B), for clips with very quiet or loud sound. Exported files are not changed."));
    // Sized for the widest value, so the buttons after it stay put as it changes.
    m_boostButton->setFixedWidth(m_boostButton->fontMetrics().horizontalAdvance(QStringLiteral("+30 dB")) + 16);
    buildSoundBoostPopup();
    controls->addWidget(m_boostButton);

    m_inButton = new QPushButton(tr("Set In (I)"), central);
    m_inButton->setToolTip(tr("Make the current frame the first frame of the trim (I)"));
    m_outButton = new QPushButton(tr("Set Out (O)"), central);
    m_outButton->setToolTip(tr("Make the current frame the last frame of the trim (O)"));
    connect(m_inButton, &QPushButton::clicked, this, &MainWindow::setIn);
    connect(m_outButton, &QPushButton::clicked, this, &MainWindow::setOut);
    controls->addWidget(m_inButton);
    controls->addWidget(m_outButton);
    controls->addStretch(1);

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
    QHBoxLayout *readouts = nullptr;
    std::tie(m_readoutsBar, readouts) = addBar();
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
    readouts->addWidget(m_positionLabel);
    readouts->addStretch(1);
    readouts->addWidget(m_inLabel);
    readouts->addStretch(1);
    readouts->addWidget(m_outLabel);
    readouts->addStretch(1);
    readouts->addWidget(m_durationLabel);

    // Nothing but the window takes the keyboard, so Space, J/K/L and the arrows always reach it.
    for (QWidget *w : central->findChildren<QWidget *>())
        w->setFocusPolicy(Qt::NoFocus);

    setCentralWidget(central);
    central->setMouseTracking(true);     // moving the mouse brings the pointer back in the picture-only view
    m_preview->setMouseTracking(true);
    central->installEventFilter(this);
    m_preview->installEventFilter(this);

    m_ratingBar = buildRatingBar();
    statusBar()->addPermanentWidget(m_ratingBar);
    showRating();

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

void MainWindow::openClip(const QString &path, std::function<void()> then, std::function<void(const QString &)> onFailure,
                          bool checkFileDate)
{
    if (m_exporter->isRunning())
        return;
    stopPlayback();
    m_requestedPath = path;
    const int generation = ++m_openGeneration;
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
        const QString ratingKey = clip ? RatingLibrary::key(path) : QString();
        Log::setActivity(QString());
        const qint64 ms = timer.elapsed();
        QMetaObject::invokeMethod(qApp, [self, clip, ratingKey, error, generation, ms, then, onFailure, checkFileDate] {
            if (!self || generation != self->m_openGeneration)
                return;
            self->m_openingName.clear();
            if (!clip) {
                Log::error(QStringLiteral("Open failed: %1").arg(error));
                self->m_requestedPath = self->m_clip ? self->m_clip->path() : QString();
                self->statusBar()->clearMessage();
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
    // One at a time, so quick presses each count.
    m_clipSteps.append(forward);
    if (!m_isListingFolder)
        takeNextClipStep();
}

void MainWindow::takeNextClipStep()
{
    if (m_clipSteps.isEmpty())
        return;
    if (m_requestedPath.isEmpty() || m_exporter->isRunning()) {
        m_clipSteps.clear();
        return;
    }
    const bool forward = m_clipSteps.takeFirst();
    const QString path = m_requestedPath;
    m_isListingFolder = true;
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, path, forward] {
        const std::optional<ClipFolder> folder = ClipFolder::containing(path);
        QMetaObject::invokeMethod(qApp, [self, path, forward, folder] {
            if (!self)
                return;
            self->m_isListingFolder = false;
            if (!folder) {
                Log::error(QStringLiteral("Couldn't list the folder of %1").arg(QFileInfo(path).fileName()));
                self->m_clipSteps.clear();
                self->flashError(tr("DarnToc can't read this folder. Is its drive connected?"));
                return;
            }
            if (self->m_requestedPath == path)   // otherwise another clip was opened meanwhile
                self->openFirstOf(folder->clipsFrom(path, forward), *folder, forward);
            self->takeNextClipStep();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::openFirstOf(const QStringList &candidates, const ClipFolder &folder, bool forward, const QStringList &skipped)
{
    const QString dot = QStringLiteral("  ·  ");
    const QString skippedNote = skipped.isEmpty() ? QString()
        : dot + (skipped.size() == 1 ? tr("Skipped %1").arg(skipped.first()) : tr("Skipped %1 files").arg(skipped.size()));
    if (candidates.isEmpty()) {
        showViewerNote((forward ? tr("Last clip in this folder") : tr("First clip in this folder")) + skippedNote, true);
        return;
    }
    const QString path = candidates.first();
    const QString name = QFileInfo(path).fileName();
    QPointer<MainWindow> self(this);
    // The file date question would interrupt every step through a card from a camera with a wrong clock.
    // It's still asked when the clip is opened any other way.
    openClip(path, [self, folder, path, name, skippedNote, dot] {
        if (!self)
            return;
        QString note = name + skippedNote;
        if (const int place = folder.position(path); place > 0)
            note.prepend(QStringLiteral("%1 / %2").arg(place).arg(folder.clips().size()) + dot);
        // Kept settings are named, as the picture-only view has no buttons to show them.
        if (self->m_clip->previewExposure() != 0)
            note += dot + self->m_exposureValue->text();
        const WhiteBalance balance = self->m_clip->previewWhiteBalance();
        if (balance.warmth != 0)
            note += dot + tr("Temperature %1").arg(self->warmthText());
        if (balance.tint != 0)
            note += dot + tr("Tint %1").arg(signedText(qRound(balance.tint)));
        if (self->m_clip->hasAudio() && self->m_soundBoost != 0)
            note += dot + self->soundBoostText();
        self->showViewerNote(note, true);
    }, [self, candidates, folder, forward, skipped, name](const QString &error) {
        Log::info(QStringLiteral("Passed over %1: %2").arg(name, error));
        if (self)
            self->openFirstOf(candidates.mid(1), folder, forward, skipped + QStringList{name});
    }, false);
}

void MainWindow::install(std::shared_ptr<Clip> clip, const QString &ratingKey)
{
    if (m_keepSettingsAction->isChecked()) {
        if (m_clip) {
            clip->setPreviewExposure(m_clip->previewExposure());
            clip->setPreviewWhiteBalance(m_clip->previewWhiteBalance());
        }
    } else {
        m_soundBoost = 0;
    }

    if (m_backgroundCancel)
        m_backgroundCancel->store(true);
    m_backgroundCancel = std::make_shared<std::atomic<bool>>(false);

    m_audio.reset();
    m_clip = clip;
    m_ratingKey = ratingKey;
    m_audio = AudioPlayer::create(clip);
    if (m_audio) {
        m_audio->setMuted(m_muted);
        m_audio->setBoost(float(m_soundBoost));
    }
    m_timecodeCache.clear();
    m_currentFrame = 0;
    m_inFrame = 0;
    m_outFrame = lastFrame();
    m_awaitingFirstFrame = true;
    m_exposureSettle.stop();
    m_exposurePopup->hide();
    m_boostPopup->hide();
    readShotKelvin();
    showPreviewExposure();   // back to 0 for each clip opened, unless the user keeps it
    showRating();
    m_preview->setImage(QImage());
    m_timeline->setClip(frameCount(), clip->frameRate(), clip->hasAudio());
    showSoundBoost();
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
    m_clipLabel->setText(QStringLiteral("<b>%1</b>&nbsp;&nbsp;%2").arg(QFileInfo(clip->path()).fileName().toHtmlEscaped(),
                                                                       details.join(QStringLiteral("  ·  ")).toHtmlEscaped()));
    if (clip->format() == ClipFormat::Braw)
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
    m_muteButton->setIcon(style()->standardIcon(m_muted ? QStyle::SP_MediaVolumeMuted : QStyle::SP_MediaVolume));
    m_muteButton->setToolTip(m_muted ? tr("Turn sound back on (M)") : tr("Mute playback (M)"));
    m_boostButton->setVisible(hasClip && m_clip->hasAudio());
    const bool canStep = hasClip && !m_exporter->isRunning();
    m_previousClipButton->setEnabled(canStep);
    m_nextClipButton->setEnabled(canStep);
    m_ratingBar->setEnabled(canStep);
    if (m_nextClipAction)
        for (QAction *action : {m_nextClipAction, m_previousClipAction, m_saveRatingsAction})
            action->setEnabled(canStep);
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
    m_timeline->setPositions(m_currentFrame, m_inFrame, m_outFrame);
}

// ---- Keep, discard and stars -----------------------------------------------------------------

/// Under the picture, at the end of the status bar.
QWidget *MainWindow::buildRatingBar()
{
    auto *bar = new QWidget(this);
    auto *row = new QHBoxLayout(bar);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(2);
    const auto addButton = [this, bar, row](const QString &name, const QString &tip) {
        auto *button = new QToolButton(bar);
        button->setAccessibleName(name);
        button->setToolTip(tip);
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        row->addWidget(button);
        return button;
    };
    m_keepButton = addButton(tr("Keep"), tr("Mark this clip to keep (P). Press again to clear."));
    m_discardButton = addButton(tr("Discard"), tr("Mark this clip to discard (X). Press again to clear. The file is not deleted."));
    connect(m_keepButton, &QToolButton::clicked, this, [this] { toggleMark(ClipRating::Mark::Keep); });
    connect(m_discardButton, &QToolButton::clicked, this, [this] { toggleMark(ClipRating::Mark::Discard); });
    m_keepButton->setText(QStringLiteral("✓ ") + tr("Keep"));
    m_discardButton->setText(QStringLiteral("✕ ") + tr("Discard"));
    row->addSpacing(6);
    for (int n = 1; n <= ClipRating::kMaxStars; n++) {
        QToolButton *star = addButton(tr("Stars") + QStringLiteral(" %1").arg(n), tr("Give this clip 1 to 5 stars (1–5). 0 clears them."));
        connect(star, &QToolButton::clicked, this, [this, n] { setStars(m_ratings.rating(m_ratingKey).stars == n ? 0 : n); });
        m_starButtons << star;
    }
    return bar;
}

/// P and X keys. The mark the clip already has is taken off again.
void MainWindow::toggleMark(ClipRating::Mark mark)
{
    ClipRating rating = m_ratings.rating(m_ratingKey);
    rating.mark = rating.mark == mark ? ClipRating::Mark::None : mark;
    setRating(rating);
}

/// 1 to 5 keys; 0 clears.
void MainWindow::setStars(int stars)
{
    ClipRating rating = m_ratings.rating(m_ratingKey);
    rating.stars = qBound(0, stars, ClipRating::kMaxStars);
    setRating(rating);
}

void MainWindow::setRating(const ClipRating &rating)
{
    if (!m_clip || m_ratingKey.isEmpty())
        return;
    QString error;
    if (m_ratings.set(rating, m_ratingKey, &error))
        showViewerNote(rating.isEmpty() ? tr("Mark and stars cleared") : rating.summary());
    else
        flashError(error);
    showRating();
}

void MainWindow::showRating()
{
    const ClipRating rating = m_clip ? m_ratings.rating(m_ratingKey) : ClipRating();
    const bool keep = rating.mark == ClipRating::Mark::Keep, discard = rating.mark == ClipRating::Mark::Discard;
    m_keepButton->setStyleSheet(keep ? QStringLiteral("color: #16a34a; font-weight: bold;") : QString());
    m_discardButton->setStyleSheet(discard ? QStringLiteral("color: #dc2626; font-weight: bold;") : QString());
    for (int i = 0; i < m_starButtons.size(); i++) {
        const bool on = i < rating.stars;
        m_starButtons[i]->setText(on ? QStringLiteral("★") : QStringLiteral("☆"));
        m_starButtons[i]->setStyleSheet(on ? QStringLiteral("color: #d97706;") : QString());
    }

    // In the picture-only view the buttons are hidden, so a badge says it.
    QStringList parts;
    if (keep || discard)
        parts << QStringLiteral("<span style='color:%1'>%2</span>").arg(keep ? QStringLiteral("#4ade80") : QStringLiteral("#f87171"),
                                                                        keep ? QStringLiteral("✓") : QStringLiteral("✕"));
    if (rating.stars > 0)
        parts << QStringLiteral("<span style='color:#facc15'>%1</span>").arg(rating.starsText());
    m_preview->setBadge(m_fullView ? parts.join(QStringLiteral("&nbsp;&nbsp;")) : QString());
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
        const std::optional<ClipFolder> folder = ClipFolder::containing(path);
        QList<std::pair<QString, QString>> clips;
        if (folder)
            for (const QString &clip : folder->clips())
                clips.append({QFileInfo(clip).fileName(), RatingLibrary::key(clip)});
        const bool readable = folder.has_value();
        QMetaObject::invokeMethod(qApp, [self, path, clips, readable] {
            if (!self)
                return;
            if (!readable) {
                self->flashError(tr("DarnToc can't read this folder. Is its drive connected?"));
                return;
            }
            const QString csv = self->m_ratings.csv(clips);
            if (csv.isEmpty()) {
                self->showViewerNote(tr("No clips in this folder have a mark or stars"), true);
                return;
            }
            const QDir dir = QFileInfo(path).absoluteDir();
            const QString name = dir.isRoot() ? QStringLiteral("DarnToc") : dir.dirName();
            const QString destination = QFileDialog::getSaveFileName(self, tr("Save Ratings List"),
                dir.filePath(name + QStringLiteral(".csv")), tr("Spreadsheet (*.csv)"));
            if (destination.isEmpty())
                return;
            // The byte order mark tells Excel it's UTF-8, for names with accents.
            QSaveFile file(destination);
            const QByteArray data = "\xEF\xBB\xBF" + csv.toUtf8();
            if (file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit()) {
                Log::info(QStringLiteral("Ratings list saved: %1").arg(QFileInfo(destination).fileName()));
                self->statusBar()->showMessage(tr("Saved %1").arg(QFileInfo(destination).fileName()), 6000);
            } else {
                Log::error(QStringLiteral("Couldn't save the ratings list: %1").arg(file.errorString()));
                QMessageBox::warning(self, tr("DarnToc"),
                    tr("Couldn't save %1 (%2).").arg(QFileInfo(destination).fileName(), file.errorString()));
            }
        }, Qt::QueuedConnection);
    });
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
    const int key = event->key();
    if (mods == Qt::ControlModifier && (key == Qt::Key_Left || key == Qt::Key_Right)) {
        if (once)
            openAdjacentClip(key == Qt::Key_Right);
        return;
    }
    if (!m_clip || m_exporter->isRunning() || mods != Qt::NoModifier) {
        QMainWindow::keyPressEvent(event);
        return;
    }
    const bool shuttleKey = key == Qt::Key_J || key == Qt::Key_K || key == Qt::Key_L || key == Qt::Key_Space;
    if (event->isAutoRepeat() && shuttleKey) {
        event->accept();
        return;
    }

    // Held down, a step every 0.15 s rather than at the keyboard's repeat rate.
    const auto nudgeIsDue = [this, once] {
        if (!once && m_lastNudge.isValid() && m_lastNudge.elapsed() <= 150)
            return false;
        m_lastNudge.start();
        return true;
    };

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
        if (nudgeIsDue())
            nudgePreviewExposure(key == Qt::Key_U);
        return;
    case Qt::Key_T:
    case Qt::Key_V:
        if (nudgeIsDue())
            nudgeWhiteBalance(shift, key == Qt::Key_T);
        return;
    case Qt::Key_Y:
    case Qt::Key_B:
        if (m_clip->hasAudio() && nudgeIsDue())
            nudgeSoundBoost(key == Qt::Key_Y);
        return;
    case Qt::Key_P:     if (once) toggleMark(ClipRating::Mark::Keep); return;
    case Qt::Key_X:     if (once) toggleMark(ClipRating::Mark::Discard); return;
    case Qt::Key_0:
    case Qt::Key_1:
    case Qt::Key_2:
    case Qt::Key_3:
    case Qt::Key_4:
    case Qt::Key_5:
        if (once)
            setStars(key - Qt::Key_0);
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
            m_lookMenu->addAction(tr("Your own LUTs can't be used on ProRes RAW"))->setEnabled(false);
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

/// Only the picture, filmstrip and waveform, worked from the keyboard.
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
        m_boostPopup->hide();
    }
    m_fullView = on;
    showRating();

    // The menu bar's shortcuts go with it: export and the queue panel need the normal window.
    for (QWidget *w : std::initializer_list<QWidget *>{menuBar(), statusBar(), m_topBar, m_controlsBar, m_readoutsBar})
        w->setVisible(!on);
    m_queueDock->setVisible(!on && m_queueBeforeFullView);
    m_timeline->setStripsOnly(on);
    auto *layout = centralWidget()->layout();
    layout->setContentsMargins(on ? QMargins(0, 0, 0, 0) : QMargins(10, 8, 10, 6));
    layout->setSpacing(on ? 4 : 8);
    QPalette colours = on ? QPalette(Qt::black) : QPalette();
    centralWidget()->setAutoFillBackground(on);
    if (on)
        colours.setColor(QPalette::Highlight, palette().color(QPalette::Highlight));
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
    return QMainWindow::eventFilter(watched, event);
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

// ---- Exposure, white balance and volume ------------------------------------------------------

namespace {
/// Opens above its button. Remembers when it closed: pressing the button closes it first, and that press
/// shouldn't reopen it.
class SliderPopup : public QFrame
{
public:
    SliderPopup(QPushButton *button, QWidget *parent) : QFrame(parent, Qt::Popup), m_button(button)
    {
        setFrameShape(QFrame::StyledPanel);
        connect(button, &QPushButton::pressed, this, [this] { m_opens = !m_closed.isValid() || m_closed.elapsed() >= 150; });
        connect(button, &QPushButton::clicked, this, [this] { if (m_opens) open(); });
    }

    struct Row
    {
        QSlider *slider;
        QLabel *value;
        QPushButton *reset;
    };

    /// A title and value over a slider with a Reset button. `gradient` is the slider's colours, if it has any.
    Row addRow(const QString &title, int minimum, int maximum, int pageStep, const QString &gradient = {})
    {
        auto *layout = static_cast<QVBoxLayout *>(this->layout());
        if (!layout)
            layout = new QVBoxLayout(this);
        auto *top = new QHBoxLayout();
        top->addWidget(new QLabel(title, this));
        top->addStretch(1);
        Row row{new QSlider(Qt::Horizontal, this), new QLabel(this), new QPushButton(tr("Reset"), this)};
        top->addWidget(row.value);
        layout->addLayout(top);

        row.slider->setRange(minimum, maximum);
        row.slider->setPageStep(pageStep);
        row.slider->setMinimumWidth(240);
        row.slider->setAccessibleName(title);
        row.reset->setAutoDefault(false);
        auto *bottom = new QHBoxLayout();
        auto *track = new QVBoxLayout();
        track->setSpacing(0);
        track->addWidget(row.slider);
        if (!gradient.isEmpty()) {
            auto *colours = new QWidget(this);
            colours->setFixedHeight(3);
            colours->setAttribute(Qt::WA_StyledBackground);
            colours->setStyleSheet(QStringLiteral("background: qlineargradient(x1:0, y1:0, x2:1, y2:0, %1);").arg(gradient));
            track->addWidget(colours);
        }
        bottom->addLayout(track, 1);
        bottom->addWidget(row.reset);
        layout->addLayout(bottom);
        if (!m_first)
            m_first = row.slider;
        QSlider *slider = row.slider;
        connect(row.reset, &QPushButton::clicked, slider, [slider] { slider->setValue(0); });
        return row;
    }

protected:
    void hideEvent(QHideEvent *event) override
    {
        m_closed.start();
        QFrame::hideEvent(event);
    }

private:
    void open()
    {
        adjustSize();
        const QPoint corner = m_button->mapToGlobal(QPoint(m_button->width(), 0));
        const QRect area = m_button->screen()->availableGeometry();
        const int left = qBound(area.left(), corner.x() - width(), qMax(area.left(), area.right() - width()));
        move(left, qMax(area.top(), corner.y() - height() - 4));
        show();
        if (m_first)
            m_first->setFocus();
    }

    QPushButton *m_button;
    QSlider *m_first = nullptr;
    bool m_opens = true;
    QElapsedTimer m_closed;
};
}

QWidget *MainWindow::makeKeepSettingsBox(QWidget *parent)
{
    auto *box = new QCheckBox(m_keepSettingsAction->text(), parent);
    box->setChecked(m_keepSettingsAction->isChecked());
    connect(box, &QCheckBox::toggled, m_keepSettingsAction, &QAction::setChecked);
    connect(m_keepSettingsAction, &QAction::toggled, box, &QCheckBox::setChecked);
    return box;
}

/// The sliders under the sun button. Only the preview changes.
void MainWindow::buildExposurePopup()
{
    auto *popup = new SliderPopup(m_exposureButton, this);
    m_exposurePopup = popup;
    const auto exposure = popup->addRow(tr("Preview exposure"), -kMaxExposure * 10, kMaxExposure * 10, 10);
    m_exposureSlider = exposure.slider;
    m_exposureValue = exposure.value;
    m_exposureReset = exposure.reset;
    m_exposureSlider->setTickInterval(10);
    m_exposureSlider->setTickPosition(QSlider::TicksBelow);
    const auto warmth = popup->addRow(tr("Temperature"), -WhiteBalance::kMaxWarmth, WhiteBalance::kMaxWarmth, 10,
                                      QStringLiteral("stop:0 #3b82f6, stop:1 #f59e0b"));
    m_warmthSlider = warmth.slider;
    m_warmthValue = warmth.value;
    m_warmthReset = warmth.reset;
    const auto tint = popup->addRow(tr("Tint"), -WhiteBalance::kMaxTint, WhiteBalance::kMaxTint, 5,
                                    QStringLiteral("stop:0 #22c55e, stop:1 #ec4899"));
    m_tintSlider = tint.slider;
    m_tintValue = tint.value;
    m_tintReset = tint.reset;
    m_balanceNote = new QLabel(tr("Temperature and tint are approximate for ProRes."), popup);
    popup->layout()->addWidget(m_balanceNote);
    popup->layout()->addWidget(makeKeepSettingsBox(popup));
    popup->layout()->addWidget(new QLabel(tr("Exported files are not changed."), popup));

    // The filmstrip follows once the slider is let go, or shortly after a click or key press.
    m_exposureSettle.setSingleShot(true);
    m_exposureSettle.setInterval(300);
    connect(&m_exposureSettle, &QTimer::timeout, this, &MainWindow::previewExposureSettled);
    connect(m_exposureSlider, &QSlider::valueChanged, this, [this](int tenths) { setPreviewExposure(tenths / 10.0f); });
    connect(m_warmthSlider, &QSlider::valueChanged, this, [this](int warmth) {
        if (m_clip)
            setWhiteBalance({float(warmth), m_clip->previewWhiteBalance().tint});
    });
    connect(m_tintSlider, &QSlider::valueChanged, this, [this](int tint) {
        if (m_clip)
            setWhiteBalance({m_clip->previewWhiteBalance().warmth, float(tint)});
    });
    for (QSlider *slider : {m_exposureSlider, m_warmthSlider, m_tintSlider}) {
        connect(slider, &QSlider::valueChanged, this, [this, slider] {
            if (!slider->isSliderDown())
                m_exposureSettle.start();
        });
        connect(slider, &QSlider::sliderReleased, this, [this] { m_exposureSettle.start(); });
    }
    showPreviewExposure();
}

/// The slider under the dB button. Only the preview changes.
void MainWindow::buildSoundBoostPopup()
{
    auto *popup = new SliderPopup(m_boostButton, this);
    m_boostPopup = popup;
    const auto row = popup->addRow(tr("Preview volume"), SoundBoost::kMinDecibels, SoundBoost::kMaxDecibels, kSoundBoostStep);
    m_boostSlider = row.slider;
    m_boostValue = row.value;
    m_boostReset = row.reset;
    popup->layout()->addWidget(makeKeepSettingsBox(popup));
    popup->layout()->addWidget(new QLabel(tr("Exported files are not changed."), popup));
    connect(m_boostSlider, &QSlider::valueChanged, this, &MainWindow::setSoundBoost);
    showSoundBoost();
}

void MainWindow::setSoundBoost(int decibels)
{
    if (!m_clip || !m_clip->hasAudio())
        return;
    m_soundBoost = qBound(SoundBoost::kMinDecibels, decibels, SoundBoost::kMaxDecibels);
    if (m_audio)
        m_audio->setBoost(float(m_soundBoost));
    showSoundBoost();
}

/// Y and B keys.
void MainWindow::nudgeSoundBoost(bool up)
{
    setSoundBoost(m_soundBoost + (up ? kSoundBoostStep : -kSoundBoostStep));
    showViewerNote(m_muted ? soundBoostText() + QStringLiteral("  ·  ") + tr("Muted") : soundBoostText());
}

QString MainWindow::soundBoostText() const { return signedText(m_soundBoost) + QStringLiteral(" dB"); }

void MainWindow::showSoundBoost()
{
    m_boostButton->setText(soundBoostText());
    m_boostButton->setStyleSheet(m_soundBoost == 0 ? QString() : QStringLiteral("color: #d97706;"));
    m_boostValue->setText(soundBoostText());
    m_boostReset->setEnabled(m_soundBoost != 0);
    m_timeline->setWaveformBoost(float(m_soundBoost));
    const QSignalBlocker blocker(m_boostSlider);
    m_boostSlider->setValue(m_soundBoost);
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
    if (!m_clip)
        return;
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
    QString text = signedText(qRound(balance.warmth));
    if (m_shotKelvin > 0)
        text += QStringLiteral("  (%1 K)").arg(qRound(balance.kelvinFrom(m_shotKelvin) / 50) * 50);
    return text;
}

/// ProRes doesn't record one.
void MainWindow::readShotKelvin()
{
    m_shotKelvin = 0;
    if (!m_clip || m_clip->format() != ClipFormat::Braw)
        return;
    std::shared_ptr<Clip> clip = m_clip;
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, clip] {
        clip->readFrameMetadata(0, [self, clip](QVariantMap map, bool) {
            const float kelvin = map.value(QStringLiteral("processing_white_balance_kelvin")).toFloat();
            QMetaObject::invokeMethod(qApp, [self, clip, kelvin] {
                if (!self || self->m_clip != clip || kelvin <= 0)
                    return;
                self->m_shotKelvin = kelvin;
                self->showPreviewExposure();
            }, Qt::QueuedConnection);
        });
    });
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

/// Redraws the filmstrip at the exposure and white balance now set. Not done while a slider is moving.
void MainWindow::previewExposureSettled()
{
    if (m_clip) {
        const WhiteBalance balance = m_clip->previewWhiteBalance();
        Log::info(QStringLiteral("Preview exposure: %1 stops, temperature %2, tint %3")
                      .arg(double(m_clip->previewExposure()), 0, 'f', 1).arg(double(balance.warmth)).arg(double(balance.tint)));
    }
    generateThumbnails(true);
}

void MainWindow::showPreviewExposure()
{
    const int tenths = m_clip ? qRound(m_clip->previewExposure() * 10) : 0;
    const QString value = tenths == 0 ? QStringLiteral("0")
                                      : QStringLiteral("%1%2").arg(tenths > 0 ? QStringLiteral("+") : QStringLiteral("−"))
                                            .arg(std::abs(tenths) / 10.0, 0, 'f', 1);
    m_exposureButton->setText(QStringLiteral("☀ %1").arg(value));
    const WhiteBalance balance = m_clip ? m_clip->previewWhiteBalance() : WhiteBalance();
    m_exposureButton->setStyleSheet(tenths == 0 && balance.isNone() ? QString() : QStringLiteral("color: #d97706;"));
    m_exposureValue->setText(tr("%1 stops").arg(value));
    m_exposureReset->setEnabled(tenths != 0);
    m_warmthValue->setText(warmthText());
    m_warmthReset->setEnabled(balance.warmth != 0);
    m_tintValue->setText(signedText(qRound(balance.tint)));
    m_tintReset->setEnabled(balance.tint != 0);
    m_balanceNote->setVisible(m_clip && m_clip->format() == ClipFormat::ProRes);
    const QSignalBlocker blockers[] = {QSignalBlocker(m_exposureSlider), QSignalBlocker(m_warmthSlider), QSignalBlocker(m_tintSlider)};
    m_exposureSlider->setValue(tenths);
    m_warmthSlider->setValue(qRound(balance.warmth));
    m_tintSlider->setValue(qRound(balance.tint));
}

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
    const QFileInfo source(m_clip->path());
    const QString ext = m_clip->fileExtension();
    const QString suggested = source.dir().filePath(QStringLiteral("%1_%2-%3.%4")
                                                        .arg(source.completeBaseName()).arg(m_inFrame).arg(m_outFrame).arg(ext));
    const QString destination = QFileDialog::getSaveFileName(this, tr("Export Trimmed Clip"), suggested,
        m_clip->format() == ClipFormat::ProRes ? tr("ProRes (*.mov)") : tr("Blackmagic RAW (*.braw)"));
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
    file->addAction(tr("&Export Trim…"), QKeySequence(QStringLiteral("Ctrl+E")), this, &MainWindow::presentExportDialog);
    file->addSeparator();
    // The keys are only shown here: they're handled in keyPressEvent, so they work in the picture-only view too.
    m_nextClipAction = file->addAction(tr("&Next Clip") + QStringLiteral("\tCtrl+→"), this, [this] { openAdjacentClip(true); });
    m_previousClipAction = file->addAction(tr("&Previous Clip") + QStringLiteral("\tCtrl+←"), this, [this] { openAdjacentClip(false); });
    m_saveRatingsAction = file->addAction(tr("Save &Ratings List…"), this, &MainWindow::saveRatingsList);
    for (QAction *action : {m_nextClipAction, m_previousClipAction, m_saveRatingsAction})
        action->setEnabled(false);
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
    view->addSeparator();
    view->addAction(m_keepSettingsAction);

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
            QStringLiteral("<h3>DarnToc %1</h3><p>%2</p><p><small>%3</small></p>").arg(
                QApplication::applicationVersion(),
                tr("Lossless trims for Blackmagic RAW and ProRes.").toHtmlEscaped(),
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
    const QString stem = m_clip ? QFileInfo(m_clip->path()).completeBaseName() : QStringLiteral("clip");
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
            tr("This becomes the exported file's name (.braw is added)."), QLineEdit::Normal, item.label, &ok);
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
        job.destination = QDir(folder).filePath(safeFileName(item.label) + QLatin1Char('.')
                                                + Clip::extensionFor(Clip::formatOf(item.sourcePath)));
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
