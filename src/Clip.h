#pragma once

// What DarnToc needs from an opened clip, whatever its format. BrawClip (Blackmagic RAW SDK) and
// ProResClip (FFmpeg) both provide it. Port of the Mac Clip protocol.
// Completion callbacks may run on any thread: hop to the GUI thread yourself.

#include <QImage>
#include <QString>
#include <QVariantMap>

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

enum class PreviewLook { AsShot = 0, Rec709, NoLUT };
enum class PreviewScale { Full = 0, Half, Quarter, Eighth };

struct AudioChunk
{
    quint32 channels = 0;
    quint32 frames = 0;
    std::vector<float> interleaved;   // frames * channels, -1…1
};

enum class ClipFormat { Braw, ProRes };

class Clip
{
public:
    virtual ~Clip() = default;

    /// Opens a clip with the reader for its format (.braw or .mov). Slow for big clips: call off the GUI thread.
    static std::shared_ptr<Clip> open(const QString &path, QString *error);
    static bool canOpen(const QString &path);
    static ClipFormat formatOf(const QString &path);
    /// "braw" or "mov"
    static QString extensionFor(ClipFormat format) { return format == ClipFormat::Braw ? QStringLiteral("braw") : QStringLiteral("mov"); }
    /// File-dialog filter for clips DarnToc opens.
    static QString openFilter();

    ClipFormat format() const { return formatOf(path()); }
    QString fileExtension() const { return extensionFor(format()); }

    virtual QString path() const = 0;
    virtual quint64 frameCount() const = 0;
    virtual float frameRate() const = 0;
    virtual quint32 width() const = 0;
    virtual quint32 height() const = 0;
    virtual QString cameraType() const = 0;
    virtual QString pipelineName() const = 0;

    virtual bool canPreviewRec709() const = 0;
    virtual bool hasLUT() const = 0;
    virtual QString lutMode() const = 0;
    virtual QString rec709Description() const = 0;
    virtual PreviewLook previewLook() const = 0;
    virtual void setPreviewLook(PreviewLook look) = 0;
    /// Extra exposure for decoded preview frames, in stops. Never affects trims.
    float previewExposure() const { return m_previewExposure.load(); }
    void setPreviewExposure(float stops) { m_previewExposure.store(stops); }

    virtual bool hasAudio() const = 0;
    virtual quint32 audioSampleRate() const = 0;
    virtual quint32 audioChannelCount() const = 0;
    virtual quint32 audioBitDepth() const = 0;
    virtual quint64 audioSampleCount() const = 0;
    /// Reads up to `maxFrames` sample frames from `startSample` (sample 0 = video frame 0). Synchronous.
    virtual bool readAudio(qint64 startSample, quint32 maxFrames, AudioChunk *out) = 0;

    virtual bool hasSidecar() const = 0;
    virtual QVariantMap clipMetadata() const = 0;
    virtual void readFrameMetadata(quint64 frameIndex, std::function<void(QVariantMap metadata, bool ok)> completion) = 0;
    virtual QString timecodeForFrame(quint64 frameIndex) const = 0;
    virtual void decodeFrame(quint64 frameIndex, PreviewScale scale,
                             std::function<void(QImage image, QString error)> completion) = 0;

private:
    std::atomic<float> m_previewExposure{0};
};
