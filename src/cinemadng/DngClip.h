#pragma once

// A CinemaDNG clip: a folder of numbered DNG frames, normally with a WAV. Every frame is a file of its own,
// so a trim copies files and can't alter a picture. Port of the Mac DNGClip (Core Image).

#include "Clip.h"
#include "cinemadng/DngFile.h"
#include "cinemadng/DngSequence.h"

#include <QMap>

#include <future>
#include <mutex>

class DngPicture;
class WavFile;

class DngClip : public Clip
{
public:
    /// `folder` is the clip's folder.
    static std::shared_ptr<DngClip> openDng(const QString &folder, QString *error);
    ~DngClip() override;

    /// Copies the range's frames, byte for byte and under their own names, into a new folder, and cuts the
    /// sound to match. Fails if `destination` is already there. `made` is called once the folder is ours.
    static bool trim(const QString &source, const QString &destination, quint64 startFrame, quint64 frameCount,
                     const std::function<void()> &made, const std::function<void(double)> &progress,
                     const std::function<void(const QString &)> &log, QString *error);

    ClipFormat format() const override { return ClipFormat::CinemaDng; }
    QString path() const override { return m_sequence.folder; }
    quint64 frameCount() const override { return quint64(m_sequence.frames.size()); }
    float frameRate() const override { return float(m_rate); }
    quint32 width() const override { return quint32(m_first.width); }
    quint32 height() const override { return quint32(m_first.height); }
    QString cameraType() const override { return m_cameraType; }
    QString pipelineName() const override { return QStringLiteral("DarnToc"); }

    // A raw frame is developed straight to a normal picture, so there's no log for a LUT to work on.
    bool canPreviewRec709() const override { return false; }
    bool hasLUT() const override { return false; }
    QString footageType() const override { return QStringLiteral("CinemaDNG"); }
    bool takesUserLUTs() const override { return false; }
    bool setUserLUT(std::shared_ptr<const LutCube>) override { return false; }
    QString lutMode() const override { return {}; }
    QString rec709Description() const override { return {}; }
    PreviewLook previewLook() const override { return PreviewLook::AsShot; }
    void setPreviewLook(PreviewLook) override {}

    bool hasAudio() const override;
    quint32 audioSampleRate() const override;
    quint32 audioChannelCount() const override;
    quint32 audioBitDepth() const override;
    quint64 audioSampleCount() const override;
    bool readAudio(qint64 startSample, quint32 maxFrames, AudioChunk *out) override;

    bool hasSidecar() const override { return false; }
    QVariantMap clipMetadata() const override { return m_metadata; }
    void readFrameMetadata(quint64 frameIndex, std::function<void(QVariantMap, bool)> completion) override;
    QString timecodeForFrame(quint64 frameIndex) const override;
    void decodeFrame(quint64 frameIndex, PreviewScale scale, std::function<void(QImage, QString)> completion) override;

private:
    DngClip();
    /// The frame's file, or for a missing one the last file before it.
    QString fileOf(quint64 frameIndex) const;

    DngSequence m_sequence;
    DngFile m_first;
    double m_rate = 24;
    QString m_cameraType;
    QVariantMap m_metadata;
    int m_timecodeStart = 0, m_timecodeQuanta = 24;
    bool m_dropFrame = false;

    std::mutex m_soundLock;
    std::unique_ptr<WavFile> m_sound;

    using Picture = std::shared_ptr<const DngPicture>;
    /// The frame's sensor data. When frames are asked for in order, the next few are read ahead.
    Picture picture(quint64 frameIndex);

    // The frame last shown, so that changing its exposure or colour doesn't read it again, and those ahead.
    std::mutex m_pictureLock;
    QMap<qint64, std::shared_future<Picture>> m_pictures;   // by frame
    qint64 m_lastFrame = -100, m_lastStep = 0;
    qint64 m_stride = 0;   // how far apart the frames asked for are; 0 if they're in no order
};
