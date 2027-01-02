#pragma once

// One opened .braw clip, wrapping the Blackmagic RAW SDK. Port of the Mac BRAWBridge (BRAWClip.mm).
// Each instance owns its own codec, so clips are independent. Completion and progress callbacks
// run on an SDK worker thread: hop to the GUI thread yourself (QMetaObject::invokeMethod).

#include "Clip.h"

#include <atomic>

class BrawClip : public Clip
{
public:
    /// SDK version string, e.g. "6.1.0.12". Empty if the SDK could not be loaded.
    static QString sdkVersion();
    /// Receives diagnostic messages (step timings, SDK warnings). May be called on any thread.
    static void setLogHandler(std::function<void(const QString &)> handler);

    /// Opens a clip. Slow for big clips: call off the GUI thread. Returns null and sets `error` on failure.
    static std::shared_ptr<BrawClip> openBraw(const QString &path, QString *error);

    ~BrawClip() override;
    BrawClip(const BrawClip &) = delete;
    BrawClip &operator=(const BrawClip &) = delete;

    ClipFormat format() const override { return ClipFormat::Braw; }
    QString path() const override { return m_path; }
    quint64 frameCount() const override { return m_frameCount; }
    float frameRate() const override { return m_frameRate; }
    quint32 width() const override { return m_width; }
    quint32 height() const override { return m_height; }
    QString cameraType() const override { return m_cameraType; }
    QString pipelineName() const override { return m_pipelineName; }

    bool canPreviewRec709() const override { return m_canPreviewRec709; }
    bool hasLUT() const override { return m_hasLUT; }
    QString lutTitle() const override { return m_lutTitle; }
    QString footageType() const override { return m_footageType; }
    bool takesUserLUTs() const override { return true; }
    bool setUserLUT(std::shared_ptr<const LutCube> cube) override;
    QString lutMode() const override { return m_lutMode; }
    QString rec709Description() const override { return m_rec709Description; }
    PreviewLook previewLook() const override { return m_previewLook.load(); }
    void setPreviewLook(PreviewLook look) override { m_previewLook.store(look); }

    bool hasAudio() const override { return m_hasAudio; }
    quint32 audioSampleRate() const override { return m_audioSampleRate; }
    quint32 audioChannelCount() const override { return m_audioChannelCount; }
    quint32 audioBitDepth() const override { return m_audioBitDepth; }
    quint64 audioSampleCount() const override { return m_audioSampleCount; }
    /// Reads up to `maxFrames` sample frames from `startSample`. Synchronous; call off the GUI thread.
    bool readAudio(qint64 startSample, quint32 maxFrames, AudioChunk *out) override;

    /// True if a .sidecar next to the clip was loaded. Its settings are written into trimmed files.
    bool hasSidecar() const override { return m_hasSidecar; }
    /// Clip-level metadata (camera, lens, scene/take…). Large arrays are summarised.
    QVariantMap clipMetadata() const override;
    /// Per-frame metadata (ISO, white balance, shutter…) plus the frame's processing settings.
    void readFrameMetadata(quint64 frameIndex, std::function<void(QVariantMap metadata, bool ok)> completion) override;

    QString timecodeForFrame(quint64 frameIndex) const override;

    /// Decodes one frame to an RGB image using the current preview look.
    void decodeFrame(quint64 frameIndex, PreviewScale scale,
                     std::function<void(QImage image, QString error)> completion) override;

    /// Lossless SDK trim of frames [startFrame, startFrame + frameCount) to a new .braw. One at a time.
    bool trim(const QString &destination, quint64 startFrame, quint64 frameCount,
              std::function<void(float)> progress, std::function<void(QString error)> completion,
              QString *error);
    /// Aborts the running trim and refuses later ones on this clip. Never blocks.
    void cancelTrim();
    /// Blocks until every job submitted on this clip has called back. Call off the GUI thread.
    void waitForOutstandingJobs();

    struct Impl;

private:
    BrawClip();
    bool init(const QString &path, QString *error);
    void prepareLUTAttributes();
    void readFootageType();
    void prepareRec709Attributes();
    void prepareAudio();
    void *copyFrameAttributesAtFrame(quint64 frameIndex);

    std::unique_ptr<Impl> d;

    QString m_path;
    quint64 m_frameCount = 0;
    float m_frameRate = 0;
    quint32 m_width = 0, m_height = 0;
    QString m_cameraType;
    QString m_pipelineName = QStringLiteral("CPU");

    bool m_canPreviewRec709 = false;
    bool m_hasLUT = false;
    QString m_lutMode;
    QString m_lutTitle;
    QString m_footageType = QStringLiteral("Blackmagic RAW");
    QString m_rec709Description;
    std::atomic<PreviewLook> m_previewLook{PreviewLook::AsShot};

    bool m_hasAudio = false;
    quint32 m_audioSampleRate = 0, m_audioChannelCount = 0, m_audioBitDepth = 0;
    quint64 m_audioSampleCount = 0;

    bool m_hasSidecar = false;
};
