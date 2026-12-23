#include "MainWindow.h"

#include "AudioPlayer.h"
#include "Diagnostics.h"
#include "Dialogs.h"
#include "FileDates.h"
#include "HelpWindow.h"
#include "Translation.h"
#include "Exporter.h"
#include "Log.h"
#include "PreviewWidget.h"
#include "QueuePanel.h"
#include "TimelineWidget.h"
#include "Waveform.h"
#include "braw/BrawClip.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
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
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QStatusBar>
#include <QThreadPool>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <future>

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

    auto *central = new QWidget(this);
    auto *layout = new QVBoxLayout(central);
    layout->setContentsMargins(10, 8, 10, 6);
    layout->setSpacing(8);

    // Top bar
    auto *top = new QHBoxLayout();
    auto *openButton = new QPushButton(tr("Open…"), central);
    openButton->setToolTip(tr("Open a .braw or ProRes .mov clip (Ctrl+O). You can also drag one onto the window."));
    connect(openButton, &QPushButton::clicked, this, &MainWindow::presentOpenDialog);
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
    top->addWidget(m_clipLabel, 1);
    top->addWidget(m_infoButton);
    top->addWidget(m_addQueueButton);
    top->addWidget(m_queueButton);
    layout->addLayout(top);

    m_preview = new PreviewWidget(central);
    m_preview->setPlaceholder(tr("Open a Blackmagic RAW or ProRes clip (Ctrl+O), or drop one here."));
    layout->addWidget(m_preview, 1);

    m_timeline = new TimelineWidget(central);
    connect(m_timeline, &TimelineWidget::scrubbed, this, [this](int f) { stopPlayback(); seek(f); });
    connect(m_timeline, &TimelineWidget::inDragged, this, [this](int f) { stopPlayback(); dragIn(f); });
    connect(m_timeline, &TimelineWidget::outDragged, this, [this](int f) { stopPlayback(); dragOut(f); });
    layout->addWidget(m_timeline);

    // Transport and actions
    auto *controls = new QHBoxLayout();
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

    m_inButton = new QPushButton(tr("Set In (I)"), central);
    m_inButton->setToolTip(tr("Make the current frame the first frame of the trim (I)"));
    m_outButton = new QPushButton(tr("Set Out (O)"), central);
    m_outButton->setToolTip(tr("Make the current frame the last frame of the trim (O)"));
    connect(m_inButton, &QPushButton::clicked, this, &MainWindow::setIn);
    connect(m_outButton, &QPushButton::clicked, this, &MainWindow::setOut);
    controls->addWidget(m_inButton);
    controls->addWidget(m_outButton);
    controls->addStretch(1);

    m_lutBox = new QCheckBox(tr("LUT"), central);
    m_lutBox->setChecked(true);
    m_lutBox->setToolTip(tr("This clip has a LUT built in. Turn it off to see the log image underneath. Exported files are not changed."));
    connect(m_lutBox, &QCheckBox::toggled, this, &MainWindow::applyPreviewLook);
    m_rec709Box = new QCheckBox(tr("Rec.709"), central);
    m_rec709Box->setChecked(true);
    connect(m_rec709Box, &QCheckBox::toggled, this, &MainWindow::applyPreviewLook);
    m_scaleCombo = new QComboBox(central);
    m_scaleCombo->addItems({tr("Full"), QStringLiteral("1/2"), QStringLiteral("1/4"), QStringLiteral("1/8")});
    m_scaleCombo->setCurrentIndex(int(PreviewScale::Quarter));
    m_scaleCombo->setToolTip(tr("Preview resolution. Lower is faster; exports are always full quality."));
    connect(m_scaleCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
        m_previewScale = PreviewScale(i);
        requestFrame(m_currentFrame);
    });
    m_exposureButton = new QPushButton(central);
    m_exposureButton->setAccessibleName(tr("Preview exposure"));
    m_exposureButton->setToolTip(tr("Brighten or darken the preview, for very dark or bright clips. Exported files are not changed."));
    buildExposurePopup();
    m_exportButton = new QPushButton(tr("Export Trim…"), central);
    m_exportButton->setDefault(true);
    m_exportButton->setToolTip(tr("Save frames In to Out as a new lossless clip (Ctrl+E)"));
    connect(m_exportButton, &QPushButton::clicked, this, &MainWindow::presentExportDialog);
    controls->addWidget(m_lutBox);
    controls->addWidget(m_rec709Box);
    controls->addWidget(m_exposureButton);
    controls->addWidget(new QLabel(tr("Preview"), central));
    controls->addWidget(m_scaleCombo);
    controls->addWidget(m_exportButton);
    layout->addLayout(controls);

    // Readouts
    auto *readouts = new QHBoxLayout();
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
    layout->addLayout(readouts);

    // Nothing but the window takes the keyboard, so Space, J/K/L and the arrows always reach it.
    for (QWidget *w : central->findChildren<QWidget *>())
        w->setFocusPolicy(Qt::NoFocus);

    setCentralWidget(central);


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

void MainWindow::openClip(const QString &path, std::function<void()> then)
{
    if (m_exporter->isRunning())
        return;
    stopPlayback();
    const int generation = ++m_openGeneration;
    m_openingName = QFileInfo(path).fileName();
    Log::info(QStringLiteral("Open requested: %1").arg(m_openingName));
    statusBar()->showMessage(tr("Opening %1…").arg(m_openingName));
    updateControls();

    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, path, generation, then] {
        QElapsedTimer timer;
        timer.start();
        Log::info(QStringLiteral("Source: %1").arg(Diagnostics::describeFile(path)));
        Log::setActivity(QStringLiteral("Open clip %1").arg(QFileInfo(path).fileName()));
        QString error;
        std::shared_ptr<Clip> clip = Clip::open(path, &error);
        Log::setActivity(QString());
        const qint64 ms = timer.elapsed();
        QMetaObject::invokeMethod(qApp, [self, clip, error, generation, ms, then] {
            if (!self || generation != self->m_openGeneration)
                return;
            self->m_openingName.clear();
            if (!clip) {
                Log::error(QStringLiteral("Open failed: %1").arg(error));
                self->statusBar()->clearMessage();
                QMessageBox::warning(self, tr("DarnToc"), error);
                self->updateControls();
                return;
            }
            Log::info(QStringLiteral("Opened %1 in %2 ms").arg(QFileInfo(clip->path()).fileName()).arg(ms));
            self->install(clip);
            if (then)
                then();
            // Let the first frame draw before asking.
            const QString openedPath = clip->path();
            QTimer::singleShot(300, self, [self, openedPath] {
                if (self && self->m_clip && self->m_clip->path() == openedPath)
                    self->offerFileDateFix(openedPath);
            });
        }, Qt::QueuedConnection);
    });
}

void MainWindow::install(std::shared_ptr<Clip> clip)
{
    if (m_backgroundCancel)
        m_backgroundCancel->store(true);
    m_backgroundCancel = std::make_shared<std::atomic<bool>>(false);

    m_audio.reset();
    m_clip = clip;
    m_audio = AudioPlayer::create(clip);
    if (m_audio)
        m_audio->setMuted(m_muted);
    m_timecodeCache.clear();
    m_currentFrame = 0;
    m_inFrame = 0;
    m_outFrame = lastFrame();
    m_awaitingFirstFrame = true;
    m_exposureSettle.stop();
    m_exposurePopup->hide();
    showPreviewExposure();   // back to 0 for each clip opened
    m_preview->setImage(QImage());
    m_timeline->setClip(frameCount(), clip->frameRate(), clip->hasAudio());
    m_timeline->setPositions(0, m_inFrame, m_outFrame);

    setWindowTitle(QStringLiteral("%1 — DarnToc").arg(QFileInfo(clip->path()).fileName()));
    QStringList details{QStringLiteral("%1×%2").arg(clip->width()).arg(clip->height()),
                        QStringLiteral("%1 fps").arg(double(clip->frameRate()), 0, 'f', 3),
                        tr("%1 frames").arg(clip->frameCount())};
    if (!clip->cameraType().isEmpty())
        details << clip->cameraType();
    details << (clip->hasAudio() ? tr("audio %1 ch %2 kHz %3-bit").arg(clip->audioChannelCount())
                                       .arg(clip->audioSampleRate() / 1000.0, 0, 'f', 1).arg(clip->audioBitDepth())
                                 : tr("no audio"));
    if (clip->hasSidecar())
        details << tr("sidecar");
    m_clipLabel->setText(QStringLiteral("<b>%1</b>&nbsp;&nbsp;%2").arg(QFileInfo(clip->path()).fileName().toHtmlEscaped(),
                                                                       details.join(QStringLiteral("  ·  ")).toHtmlEscaped()));
    if (clip->format() == ClipFormat::Braw)
        statusBar()->showMessage(tr("Blackmagic RAW SDK %1 · %2 decode").arg(BrawClip::sdkVersion(), clip->pipelineName()));
    else
        statusBar()->showMessage(tr("ProRes · decoded with FFmpeg"));

    applyPreviewLook();   // also decodes frame 0 and the filmstrip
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
    m_infoButton->setEnabled(hasClip);
    m_addQueueButton->setEnabled(hasClip);
    m_scaleCombo->setEnabled(hasClip);
    m_exposureButton->setEnabled(hasClip);
    if (m_queuePanel)
        m_queuePanel->setItems(m_queue, m_clip ? m_clip->path() : QString(), hasClip, !m_exporter->isRunning());
    // Clips with a LUT get a LUT switch; others get Rec.709 (if the SDK can convert them).
    m_lutBox->setVisible(hasClip && m_clip->hasLUT());
    m_rec709Box->setVisible(hasClip && !m_clip->hasLUT() && m_clip->canPreviewRec709());
    if (hasClip && m_clip->canPreviewRec709())
        m_rec709Box->setToolTip(tr("Show the preview as %1 so log footage looks normal. Exported files are not changed.")
                                    .arg(m_clip->rec709Description()));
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
    case Qt::Key_I:     setIn(); return;
    case Qt::Key_O:     setOut(); return;
    case Qt::Key_M:     if (m_clip->hasAudio()) setMuted(!m_muted); return;
    case Qt::Key_A:     addCurrentRangeToQueue(); return;
    default: break;
    }
    QMainWindow::keyPressEvent(event);
}

// ---- Preview ---------------------------------------------------------------------------------

void MainWindow::applyPreviewLook()
{
    if (!m_clip)
        return;
    PreviewLook look = PreviewLook::AsShot;
    if (m_clip->hasLUT())
        look = m_lutBox->isChecked() ? PreviewLook::AsShot : PreviewLook::NoLUT;
    else if (m_rec709Box->isChecked() && m_clip->canPreviewRec709())
        look = PreviewLook::Rec709;
    m_clip->setPreviewLook(look);
    requestFrame(m_currentFrame);
    generateThumbnails();
}

namespace {
/// Remembers when it closed: pressing the sun button closes it first, and that press shouldn't reopen it.
class ExposurePopup : public QFrame
{
public:
    explicit ExposurePopup(QWidget *parent) : QFrame(parent, Qt::Popup) {}
    bool justClosed() const { return m_closed.isValid() && m_closed.elapsed() < 150; }

protected:
    void hideEvent(QHideEvent *event) override
    {
        m_closed.start();
        QFrame::hideEvent(event);
    }

private:
    QElapsedTimer m_closed;
};
}

/// The slider under the sun button. Only the preview changes.
void MainWindow::buildExposurePopup()
{
    auto *popup = new ExposurePopup(this);
    m_exposurePopup = popup;
    m_exposurePopup->setFrameShape(QFrame::StyledPanel);
    auto *layout = new QVBoxLayout(m_exposurePopup);
    auto *top = new QHBoxLayout();
    top->addWidget(new QLabel(tr("Preview exposure"), m_exposurePopup));
    top->addStretch(1);
    m_exposureValue = new QLabel(m_exposurePopup);
    top->addWidget(m_exposureValue);
    layout->addLayout(top);

    auto *row = new QHBoxLayout();
    m_exposureSlider = new QSlider(Qt::Horizontal, m_exposurePopup);
    m_exposureSlider->setRange(-kMaxExposure * 10, kMaxExposure * 10);
    m_exposureSlider->setPageStep(10);
    m_exposureSlider->setTickInterval(10);
    m_exposureSlider->setTickPosition(QSlider::TicksBelow);
    m_exposureSlider->setMinimumWidth(240);
    m_exposureSlider->setAccessibleName(tr("Preview exposure"));
    m_exposureReset = new QPushButton(tr("Reset"), m_exposurePopup);
    m_exposureReset->setAutoDefault(false);
    row->addWidget(m_exposureSlider, 1);
    row->addWidget(m_exposureReset);
    layout->addLayout(row);
    layout->addWidget(new QLabel(tr("Exported files are not changed."), m_exposurePopup));

    // The filmstrip follows once the slider is let go, or shortly after a click or key press.
    m_exposureSettle.setSingleShot(true);
    m_exposureSettle.setInterval(300);
    connect(&m_exposureSettle, &QTimer::timeout, this, &MainWindow::previewExposureSettled);
    connect(m_exposureSlider, &QSlider::valueChanged, this, [this](int tenths) {
        setPreviewExposure(tenths / 10.0f);
        if (!m_exposureSlider->isSliderDown())
            m_exposureSettle.start();
    });
    connect(m_exposureSlider, &QSlider::sliderReleased, this, [this] { m_exposureSettle.start(); });
    connect(m_exposureReset, &QPushButton::clicked, this, [this] { m_exposureSlider->setValue(0); });
    connect(m_exposureButton, &QPushButton::pressed, this, [this, popup] { m_exposureOpens = !popup->justClosed(); });
    connect(m_exposureButton, &QPushButton::clicked, this, [this] {
        if (!m_exposureOpens)
            return;
        m_exposurePopup->adjustSize();
        const QPoint corner = m_exposureButton->mapToGlobal(QPoint(m_exposureButton->width(), 0));
        m_exposurePopup->move(corner - QPoint(m_exposurePopup->width(), m_exposurePopup->height() + 4));
        m_exposurePopup->show();
        m_exposureSlider->setFocus();
    });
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

/// Redraws the filmstrip at the exposure now set. Not done while the slider is moving.
void MainWindow::previewExposureSettled()
{
    if (m_clip)
        Log::info(QStringLiteral("Preview exposure: %1 stops").arg(double(m_clip->previewExposure()), 0, 'f', 1));
    generateThumbnails(true);
}

void MainWindow::showPreviewExposure()
{
    const int tenths = m_clip ? qRound(m_clip->previewExposure() * 10) : 0;
    const QString value = tenths == 0 ? QStringLiteral("0")
                                      : QStringLiteral("%1%2").arg(tenths > 0 ? QStringLiteral("+") : QStringLiteral("−"))
                                            .arg(std::abs(tenths) / 10.0, 0, 'f', 1);
    m_exposureButton->setText(QStringLiteral("☀ %1").arg(value));
    m_exposureButton->setStyleSheet(tenths == 0 ? QString() : QStringLiteral("color: #d97706;"));
    m_exposureValue->setText(tr("%1 stops").arg(value));
    m_exposureReset->setEnabled(tenths != 0);
    const QSignalBlocker blocker(m_exposureSlider);
    m_exposureSlider->setValue(tenths);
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
    const PreviewScale scale = m_previewScale;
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
        general.insert(tr("Audio"), tr("%1 ch, %2 Hz, %3-bit").arg(m_clip->audioChannelCount())
                                        .arg(m_clip->audioSampleRate()).arg(m_clip->audioBitDepth()));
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
    file->addAction(tr("E&xit"), QKeySequence::Quit, this, &QWidget::close);

    QMenu *clip = menuBar()->addMenu(tr("&Clip"));
    clip->addAction(tr("Clip &Info"), QKeySequence(QStringLiteral("Ctrl+I")), this, &MainWindow::showClipInfo);
    clip->addAction(tr("&Go to Frame or Timecode…"), QKeySequence(QStringLiteral("Ctrl+G")), this,
                    [this] { openEntry(EntryTarget::Playhead); });
    clip->addAction(tr("&Add Range to Queue\tA"), this, &MainWindow::addCurrentRangeToQueue);

    QMenu *view = menuBar()->addMenu(tr("&View"));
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
