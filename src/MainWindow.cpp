#include "MainWindow.h"

#include "AudioPlayer.h"
#include "Exporter.h"
#include "Log.h"
#include "PreviewWidget.h"
#include "TimelineWidget.h"
#include "Waveform.h"

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QMimeData>
#include <QPointer>
#include <QProcess>
#include <QProgressDialog>
#include <QPushButton>
#include <QShortcut>
#include <QStatusBar>
#include <QThreadPool>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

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
    connect(m_exporter, &Exporter::progressChanged, this, [this] {
        if (!m_exportProgress)
            return;
        m_exportProgress->setLabelText(QStringLiteral("%1\n%2").arg(
            m_exporter->jobTotal() > 1 ? tr("Exporting %1 (%2 of %3)").arg(m_exporter->currentName())
                                             .arg(m_exporter->jobIndex()).arg(m_exporter->jobTotal())
                                       : tr("Exporting %1").arg(m_exporter->currentName()),
            m_exporter->isCancelling() ? tr("Cancelling…") : m_exporter->statusLine()));
        m_exportProgress->setValue(int(m_exporter->progress() * 1000));
    });

    m_playTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_playTimer, &QTimer::timeout, this, &MainWindow::playTick);
    m_slowTimer.setSingleShot(true);
    m_slowTimer.setInterval(300);   // how long J/L must be held with K before a step becomes slow play
    connect(&m_slowTimer, &QTimer::timeout, this, [this] {
        if (m_kHeld && m_slowKey != 0)
            shuttleSlow(m_slowKey == Qt::Key_L);
    });

    buildUi();
    setAcceptDrops(true);
    setFocusPolicy(Qt::StrongFocus);
    updateControls();
    resize(1100, 780);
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
    openButton->setToolTip(tr("Open a .braw clip (Ctrl+O). You can also drag one onto the window."));
    connect(openButton, &QPushButton::clicked, this, &MainWindow::presentOpenDialog);
    m_clipLabel = new QLabel(central);
    m_infoButton = new QPushButton(tr("Clip Info"), central);
    m_infoButton->setToolTip(tr("Show camera, lens and per-frame metadata for this clip (Ctrl+I)"));
    connect(m_infoButton, &QPushButton::clicked, this, &MainWindow::showClipInfo);
    top->addWidget(openButton);
    top->addWidget(m_clipLabel, 1);
    top->addWidget(m_infoButton);
    layout->addLayout(top);

    m_preview = new PreviewWidget(central);
    m_preview->setPlaceholder(tr("Open a Blackmagic RAW clip (Ctrl+O), or drop one here."));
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
    m_exportButton = new QPushButton(tr("Export Trim…"), central);
    m_exportButton->setDefault(true);
    m_exportButton->setToolTip(tr("Save frames In to Out as a new lossless clip (Ctrl+E)"));
    connect(m_exportButton, &QPushButton::clicked, this, &MainWindow::presentExportDialog);
    controls->addWidget(m_lutBox);
    controls->addWidget(m_rec709Box);
    controls->addWidget(new QLabel(tr("Preview"), central));
    controls->addWidget(m_scaleCombo);
    controls->addWidget(m_exportButton);
    layout->addLayout(controls);

    // Readouts
    auto *readouts = new QHBoxLayout();
    QFont mono(QStringLiteral("Consolas"));
    mono.setStyleHint(QFont::Monospace);
    m_positionLabel = new QLabel(central);
    m_inLabel = new QLabel(central);
    m_outLabel = new QLabel(central);
    m_durationLabel = new QLabel(central);
    for (QLabel *l : {m_positionLabel, m_inLabel, m_outLabel, m_durationLabel}) {
        l->setFont(mono);
        l->setTextInteractionFlags(Qt::TextSelectableByMouse);
        l->setFocusPolicy(Qt::NoFocus);
    }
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

    auto *openShortcut = new QShortcut(QKeySequence::Open, this);
    connect(openShortcut, &QShortcut::activated, this, &MainWindow::presentOpenDialog);
    auto *exportShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+E")), this);
    connect(exportShortcut, &QShortcut::activated, this, &MainWindow::presentExportDialog);
    auto *infoShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+I")), this);
    connect(infoShortcut, &QShortcut::activated, this, &MainWindow::showClipInfo);

    const QString sdk = BrawClip::sdkVersion();
    statusBar()->showMessage(sdk.isEmpty() ? tr("Blackmagic RAW SDK not found")
                                           : tr("Blackmagic RAW SDK %1").arg(sdk));
    Log::info(QStringLiteral("Blackmagic RAW SDK: %1").arg(sdk.isEmpty() ? QStringLiteral("not found") : sdk));
}

// ---- Opening ---------------------------------------------------------------------------------

void MainWindow::presentOpenDialog()
{
    const QString start = m_clip ? QFileInfo(m_clip->path()).absolutePath() : QString();
    const QString path = QFileDialog::getOpenFileName(this, tr("Open Clip"), start, tr("Blackmagic RAW (*.braw)"));
    if (!path.isEmpty())
        openClip(path);
}

void MainWindow::openClip(const QString &path)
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
    QThreadPool::globalInstance()->start([self, path, generation] {
        QElapsedTimer timer;
        timer.start();
        QString error;
        std::shared_ptr<BrawClip> clip = BrawClip::open(path, &error);
        const qint64 ms = timer.elapsed();
        QMetaObject::invokeMethod(qApp, [self, clip, error, generation, ms] {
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
        }, Qt::QueuedConnection);
    });
}

void MainWindow::install(std::shared_ptr<BrawClip> clip)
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
    statusBar()->showMessage(tr("Blackmagic RAW SDK %1 · %2 decode").arg(BrawClip::sdkVersion(), clip->pipelineName()));

    applyPreviewLook();   // also decodes frame 0 and the filmstrip
    generateWaveform();
    updateControls();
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
    m_scaleCombo->setEnabled(hasClip);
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
        for (QLabel *l : {m_positionLabel, m_inLabel, m_outLabel, m_durationLabel})
            l->clear();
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

    std::shared_ptr<BrawClip> clip = m_clip;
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
void MainWindow::generateThumbnails()
{
    if (!m_clip || frameCount() <= 0)
        return;
    m_timeline->setThumbnails(QVector<QImage>(kThumbnailCount));
    std::shared_ptr<BrawClip> clip = m_clip;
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
    std::shared_ptr<BrawClip> clip = m_clip;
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
    std::shared_ptr<BrawClip> clip = m_clip;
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
    const QString suggested = source.dir().filePath(QStringLiteral("%1_%2-%3.braw")
                                                        .arg(source.completeBaseName()).arg(m_inFrame).arg(m_outFrame));
    const QString destination = QFileDialog::getSaveFileName(this, tr("Export Trimmed Clip"), suggested,
                                                             tr("Blackmagic RAW (*.braw)"));
    if (destination.isEmpty())
        return;

    ExportJob job;
    job.sourcePath = m_clip->path();
    job.startFrame = m_inFrame;
    job.frameCount = m_outFrame - m_inFrame + 1;
    job.sourceFrameCount = frameCount();
    job.destination = destination;
    job.overwrite = true;   // the save dialog already asked

    const qint64 needed = Exporter::spaceNeeded(Exporter::expectedBytes(job));
    const qint64 free = Exporter::freeBytes(QFileInfo(destination).absolutePath());
    if (free >= 0 && needed > free) {
        QMessageBox::warning(this, tr("DarnToc"),
            tr("Not enough space for this export. It needs about %1, and only %2 is free on that drive.")
                .arg(Exporter::gigabytes(needed), Exporter::gigabytes(free)));
        return;
    }

    m_exportProgress = new QProgressDialog(this);
    m_exportProgress->setWindowTitle(tr("Exporting"));
    m_exportProgress->setRange(0, 1000);
    m_exportProgress->setMinimumDuration(0);
    m_exportProgress->setAutoClose(false);
    m_exportProgress->setAutoReset(false);
    m_exportProgress->setWindowModality(Qt::WindowModal);
    m_exportProgress->setMinimumWidth(460);
    connect(m_exportProgress, &QProgressDialog::canceled, m_exporter, &Exporter::cancel);
    m_exportProgress->show();

    m_exporter->run({job});
    updateControls();
}

void MainWindow::onExportFinished(const QString &summary, const QStringList &failures, const QStringList &saved)
{
    if (m_exportProgress) {
        m_exportProgress->disconnect(m_exporter);
        m_exportProgress->close();
        m_exportProgress->deleteLater();
        m_exportProgress = nullptr;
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
        if (url.isLocalFile() && url.toLocalFile().endsWith(QLatin1String(".braw"), Qt::CaseInsensitive)) {
            event->acceptProposedAction();
            return;
        }
    }
}

void MainWindow::dropEvent(QDropEvent *event)
{
    for (const QUrl &url : event->mimeData()->urls()) {
        if (url.isLocalFile() && url.toLocalFile().endsWith(QLatin1String(".braw"), Qt::CaseInsensitive)) {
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
    event->accept();
}
