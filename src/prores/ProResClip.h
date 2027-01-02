#pragma once

// A ProRes clip in a QuickTime .mov, read with FFmpeg. Port of the Mac ProResClip (AVFoundation).
//
// ProRes is intra-frame only (every frame is a keyframe), so any frame range can be cut exactly and
// copied without re-encoding. Long-GOP codecs (H.264, HEVC) can't, so they're refused at open.

#include "Clip.h"

#include <atomic>
#include <mutex>

class ProResClip : public Clip
{
public:
    static std::shared_ptr<ProResClip> openProRes(const QString &path, QString *error);
    ~ProResClip() override;

    /// Copies frames [startFrame, startFrame + frameCount) to a new .mov without re-encoding, by editing
    /// the QuickTime atoms directly (MovTrim): the camera's track descriptions (ProRes RAW settings, colour,
    /// audio format) and metadata are kept byte for byte, PCM audio is cut at the exact sample, and the
    /// camera's timecode track starts at the new first frame. Blocks until done. `note` gets a log line.
    static bool trim(const QString &source, const QString &destination, quint64 startFrame, quint64 frameCount,
                     const std::function<void(double)> &progress, QString *error, QString *note = nullptr);

    ClipFormat format() const override { return ClipFormat::ProRes; }
    QString path() const override { return m_path; }
    quint64 frameCount() const override { return m_frameCount; }
    float frameRate() const override { return m_frameRate; }
    quint32 width() const override { return m_width; }
    quint32 height() const override { return m_height; }
    QString cameraType() const override { return m_cameraType; }
    QString pipelineName() const override { return QStringLiteral("FFmpeg"); }

    // A ProRes file carries no LUT and FFmpeg has no Rec.709 conversion for log, so apart from exposure
    // and white balance the preview is shown as recorded unless the user picks a LUT of their own.
    bool canPreviewRec709() const override { return false; }
    bool hasLUT() const override { return false; }
    QString lutMode() const override { return {}; }
    QString rec709Description() const override { return {}; }
    PreviewLook previewLook() const override { return m_previewLook.load(); }
    void setPreviewLook(PreviewLook look) override { m_previewLook.store(look); }
    QString footageType() const override { return m_footageType; }
    bool takesUserLUTs() const override { return !m_isRaw; }
    bool setUserLUT(std::shared_ptr<const LutCube> cube) override;

    bool hasAudio() const override { return m_hasAudio; }
    quint32 audioSampleRate() const override { return m_audioSampleRate; }
    quint32 audioChannelCount() const override { return m_audioChannels; }
    quint32 audioBitDepth() const override { return m_audioBitDepth; }
    quint64 audioSampleCount() const override { return m_audioSampleCount; }
    bool readAudio(qint64 startSample, quint32 maxFrames, AudioChunk *out) override;

    bool hasSidecar() const override { return false; }
    QVariantMap clipMetadata() const override { return m_metadata; }
    void readFrameMetadata(quint64 frameIndex, std::function<void(QVariantMap, bool)> completion) override;
    QString timecodeForFrame(quint64 frameIndex) const override;
    void decodeFrame(quint64 frameIndex, PreviewScale scale, std::function<void(QImage, QString)> completion) override;

    struct Impl;

private:
    ProResClip();
    // Fallback for ordinary ProRes files whose layout MovTrim doesn't handle (FFmpeg remux).
    static bool trimWithFfmpeg(const QString &source, const QString &destination, quint64 startFrame,
                               quint64 frameCount, const std::function<void(double)> &progress, QString *error);
    bool init(const QString &path, QString *error);
    QImage decodeFrameSync(quint64 frameIndex, PreviewScale scale, QString *error);
    bool restartAudio(qint64 sample);

    std::unique_ptr<Impl> d;
    std::mutex m_videoLock;
    std::mutex m_audioLock;

    QString m_path;
    quint64 m_frameCount = 0;
    float m_frameRate = 0;
    quint32 m_width = 0, m_height = 0;
    QString m_cameraType;
    QString m_codecName;
    QString m_footageType = QStringLiteral("ProRes");
    bool m_isRaw = false;
    bool m_isAppleLog = false;   // recorded with Apple Log's curve (Apple Log or Apple Log 2)
    std::atomic<PreviewLook> m_previewLook{PreviewLook::AsShot};
    std::mutex m_lutLock;
    std::shared_ptr<const LutCube> m_userLUT;
    QVariantMap m_metadata;
    int m_rotation = 0;   // degrees clockwise to display upright

    bool m_hasAudio = false;
    quint32 m_audioSampleRate = 0, m_audioChannels = 0, m_audioBitDepth = 0;
    quint64 m_audioSampleCount = 0;
};
