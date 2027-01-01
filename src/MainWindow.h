#pragma once

#include "Queue.h"
#include "Clip.h"
#include "ClipFolder.h"
#include "ClipRatings.h"
#include "LutLibrary.h"

#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <QMainWindow>
#include <QStyle>
#include <QTimer>

#include <atomic>
#include <functional>
#include <cmath>
#include <memory>

class AudioPlayer;
struct ExportJob;
class ExportProgressDialog;
class Exporter;
class ClipLabel;
class QAction;
class QCheckBox;
class QDockWidget;
class QFrame;
class QueuePanel;
class PreviewWidget;
class QComboBox;
class QLabel;
class QMenu;
class QPushButton;
class QSlider;
class QToolButton;
class TimelineWidget;
class WrappingRow;

/// The DarnToc window: preview, filmstrip/waveform timeline, transport, In/Out and export.
class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    /// `then` runs once the clip is open, unless another open replaced this one. `onFailure` runs instead
    /// if it can't be opened; without it, the reason is shown.
    void openClip(const QString &path, std::function<void()> then = {},
                  std::function<void(const QString &error)> onFailure = {}, bool checkFileDate = true);

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void buildUi();
    QToolButton *makeTransportButton(QStyle::StandardPixmap icon, const QString &tip);
    void presentOpenDialog();
    void install(std::shared_ptr<Clip> clip, const QString &ratingKey);

    // Next and previous clip in the folder
    void openAdjacentClip(bool forward);
    void openFirstOf(const QStringList &candidates, const ClipFolder &folder, bool forward, const QStringList &skipped = {});

    // Keep, discard and stars
    void buildRatingBar(WrappingRow *row);
    ClipRating rating() const { return m_ratings.rating(m_ratingKey); }
    void toggleMark(ClipRating::Mark mark);
    void setStars(int stars);
    void setRating(const ClipRating &rating);
    void showRating();
    void saveRatingsList();

    void updateControls();
    void updateLabels();

    // Navigation
    void seek(int frame);
    void step(int delta);
    void setIn();
    void setOut();
    void dragIn(int frame);
    void dragOut(int frame);
    void goToIn();
    void goToOut();

    // Playback (drops frames if decode can't keep up)
    void togglePlay();
    void play();
    void shuttle(bool forward);
    void shuttleSlow(bool forward);
    void startShuttle(double rate);
    void startPlayback(double rate, int limit);
    void stopPlayback();
    void playTick();
    bool isPlaying() const { return m_playRate != 0; }
    bool isSlowShuttle() const { return isPlaying() && std::abs(m_playRate) < 1; }
    void setMuted(bool muted);
    void endSlowShuttle();

    // Preview
    // What the preview is shown through
    void buildLookMenu();
    void updateLookButton();
    void chooseLook(const LookChoice &choice);
    void turnLookOff();
    void toggleLook();
    void flipLook();
    void addLUTs();
    void removeLUT(const QString &name);
    std::optional<LookChoice> lookFor(const Clip &clip) const;
    static std::optional<LookChoice> ownLook(const Clip &clip);
    bool isUsable(const LookChoice &choice, const Clip &clip) const;
    QString lookName(const LookChoice &look) const;
    void setLookOfClip();
    void applyPreviewLook(bool keepingOldThumbnails);

    // Picture only, full screen (F)
    void setFullView(bool on);
    void showViewerNote(const QString &text, bool inBothViews = false);
    void setFloatingInfo(bool on);
    void refreshFloatingInfo();
    void setCursorHidden(bool hidden);
    void showMarkMenu(const QPoint &position);
    PreviewScale decodeScale() const;

    void nudgePreviewExposure(bool up);
    void buildExposurePopup();
    void setWhiteBalance(const WhiteBalance &balance);
    void nudgeWhiteBalance(bool tint, bool up);
    void readShotKelvin();
    QString warmthText() const;
    QString whiteBalanceText() const;
    bool nudgeDue(bool firstPress);
    void buildBoostPopup();
    void setSoundBoost(int decibels);
    void nudgeSoundBoost(bool up);
    void showSoundBoost();
    QString soundBoostText() const;
    QCheckBox *makeKeepSettingsBox(QWidget *parent);
    void setKeepsViewSettings(bool on);
    void setPreviewExposure(float stops);
    void previewExposureSettled();
    void showPreviewExposure();
    void requestFrame(int frame);
    void decodeNext();
    void generateThumbnails(bool keepingOld = false);
    void generateWaveform();

    QString timecode(int frame);

    // Typed positions: "405", a timecode like "06:40:18:05", or "+5" / "-10" from the playhead.
    enum class EntryTarget { Playhead, InPoint, OutPoint };
    void openEntry(EntryTarget target);
    bool applyEntry(const QString &text, EntryTarget target);
    int frameFromText(const QString &text, bool *ok);
    void flashError(const QString &message);

    // File date in the future
    void offerFileDateFix(const QString &path);
    QSet<QString> m_fileDateAsked;
    void showClipInfo();

    void presentExportDialog();
    void startExport(const QList<ExportJob> &jobs);

    // Queue
    void buildMenus();
    void buildQueueDock();
    void placeQueueDock(bool left);
    void keepOnScreen();
    void addCurrentRangeToQueue();
    void removeQueueItem(const QUuid &id);
    void renameQueueItem(const QUuid &id);
    void loadQueueItem(const QUuid &id);
    void clearQueue();
    void clearExportedFromQueue();
    void exportQueue();
    void runQueueExport(const QList<QueueItem> &items, const QString &folder);
    void queueChanged();
    int pendingQueueCount() const;
    QString defaultLabel(int in, int out) const;
    void onExportFinished(const QString &summary, const QStringList &failures, const QStringList &saved);

    std::shared_ptr<Clip> m_clip;
    std::unique_ptr<AudioPlayer> m_audio;
    int m_openGeneration = 0;
    QString m_requestedPath;         // the clip last asked for, which may still be opening: Next and Previous go from here
    bool m_listingFolder = false;
    QList<bool> m_waitingSteps;      // Next (true) and Previous pressed while the folder was being listed

    RatingLibrary m_ratings;
    QString m_ratingKey;

    // View → Keep Exposure, Colour and Volume for Next Clip. Remembered; the values themselves aren't.
    bool m_keepsViewSettings = false;
    float m_shotKelvin = 0;          // what a Blackmagic RAW clip was shot at, once read; 0 if not known
    int m_soundBoost = 0;            // decibels, for the preview only
    QString m_openingName;

    int m_currentFrame = 0;
    int m_inFrame = 0;
    int m_outFrame = 0;
    int frameCount() const { return m_clip ? int(m_clip->frameCount()) : 0; }
    int lastFrame() const { return qMax(frameCount() - 1, 0); }

    PreviewScale m_previewScale = PreviewScale::Half;   // unless the user picked another; remembered

    LutLibrary m_luts;
    bool m_lookOn = true;                 // D key and the menu's Off
    std::optional<LookChoice> m_look;     // used while m_lookOn; none if the clip offers none and no LUT is chosen
    QString m_userLutInClip;              // the user LUT the open clip was last given

    bool m_fullView = false;
    Qt::WindowStates m_statesBeforeFullView;
    bool m_queueBeforeFullView = false;
    bool m_cursorHidden = false;
    QPoint m_cursorHiddenAt;
    bool m_floatingInfo = false;
    bool m_infoInFlight = false;
    bool m_infoPending = false;
    QVariantMap m_infoClip;
    QElapsedTimer m_lastNudge;
    bool m_isDecoding = false;
    int m_pendingFrame = -1;
    bool m_awaitingFirstFrame = false;
    QHash<int, QString> m_timecodeCache;
    std::shared_ptr<std::atomic<bool>> m_backgroundCancel;   // thumbnails + waveform for the open clip

    // Playback
    static constexpr int kMaxExposure = 5;   // stops either way
    static constexpr int kThumbnailCount = 16;
    static constexpr int kWaveformBins = 4000;
    static constexpr double kMaxShuttleSpeed = 8.0;
    double m_playRate = 0;   // 1 normal, 2/4/8 shuttle, ±0.5 slow, negative backwards; 0 stopped
    int m_playStartFrame = 0;
    int m_playLimit = 0;
    QElapsedTimer m_playClock;
    QTimer m_playTimer;
    bool m_muted = false;
    bool m_kHeld = false;
    int m_slowKey = 0;        // Qt::Key_J or Key_L while held with K
    QTimer m_slowTimer;

    Exporter *m_exporter = nullptr;
    ExportProgressDialog *m_exportDialog = nullptr;

    QList<QueueItem> m_queue;
    QueuePanel *m_queuePanel = nullptr;
    QDockWidget *m_queueDock = nullptr;
    QAction *m_queueLeftAction = nullptr;
    QPushButton *m_addQueueButton = nullptr;
    QPushButton *m_queueButton = nullptr;

    // Widgets
    PreviewWidget *m_preview = nullptr;
    TimelineWidget *m_timeline = nullptr;
    QPushButton *m_positionLabel = nullptr;
    QPushButton *m_inLabel = nullptr;
    QPushButton *m_outLabel = nullptr;
    QLabel *m_durationLabel = nullptr;
    ClipLabel *m_clipLabel = nullptr;
    QToolButton *m_previousClipButton = nullptr;
    QToolButton *m_nextClipButton = nullptr;
    QList<QAction *> m_folderActions;      // File menu items that need a clip
    QWidget *m_topBar = nullptr;
    QWidget *m_controlsBar = nullptr;
    QWidget *m_readoutsBar = nullptr;
    WrappingRow *m_readouts = nullptr;
    QPushButton *m_lookButton = nullptr;
    QMenu *m_lookMenu = nullptr;
    QAction *m_fullViewAction = nullptr;
    QComboBox *m_scaleCombo = nullptr;
    QPushButton *m_exposureButton = nullptr;
    QFrame *m_exposurePopup = nullptr;
    QSlider *m_exposureSlider = nullptr;   // tenths of a stop
    QLabel *m_exposureValue = nullptr;
    QPushButton *m_exposureReset = nullptr;
    QTimer m_exposureSettle;
    QSlider *m_warmthSlider = nullptr;     // mireds
    QLabel *m_warmthValue = nullptr;
    QPushButton *m_warmthReset = nullptr;
    QSlider *m_tintSlider = nullptr;
    QLabel *m_tintValue = nullptr;
    QPushButton *m_tintReset = nullptr;
    QLabel *m_balanceNote = nullptr;       // shown for ProRes
    QPushButton *m_boostButton = nullptr;
    QSlider *m_boostSlider = nullptr;      // decibels
    QLabel *m_boostValue = nullptr;
    QPushButton *m_boostReset = nullptr;
    QAction *m_keepSettingsAction = nullptr;
    QList<QCheckBox *> m_keepSettingsBoxes;
    QPushButton *m_keepButton = nullptr;
    QPushButton *m_discardButton = nullptr;
    QList<QPushButton *> m_starButtons;
    QPushButton *m_infoButton = nullptr;
    QToolButton *m_goInButton = nullptr;
    QToolButton *m_backButton = nullptr;
    QToolButton *m_playButton = nullptr;
    QToolButton *m_forwardButton = nullptr;
    QToolButton *m_goOutButton = nullptr;
    QToolButton *m_muteButton = nullptr;
    QPushButton *m_inButton = nullptr;
    QPushButton *m_outButton = nullptr;
    QPushButton *m_exportButton = nullptr;
};
