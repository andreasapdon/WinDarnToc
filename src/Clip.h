#pragma once

// What DarnToc needs from an opened clip, whatever its format. BrawClip (Blackmagic RAW SDK), ProResClip
// (FFmpeg) and DngClip (our own) provide it. Port of the Mac Clip protocol.
// Completion callbacks may run on any thread: hop to the GUI thread yourself.

#include "LutCube.h"
#include "WhiteBalance.h"

#include <QImage>
#include <QString>
#include <QVariantMap>

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

enum class PreviewLook
{
    AsShot = 0,   // the clip's own settings
    Rec709,       // the SDK's Rec.709 conversion
    NoLUT,        // the clip's own settings with its LUT off
    LUT,          // the clip's own settings with its LUT on, even if the clip has it disabled
    UserLUT       // the clip's own settings with the LUT given to setUserLUT
};
enum class PreviewScale { Full = 0, Half, Quarter, Eighth };

struct AudioChunk
{
    quint32 channels = 0;
    quint32 frames = 0;
    std::vector<float> interleaved;   // frames * channels, -1…1
};

enum class ClipFormat { Braw, ProRes, CinemaDng };

class Clip
{
public:
    virtual ~Clip() = default;

    /// Opens a clip with the reader for its format. Slow for big clips: call off the GUI thread.
    static std::shared_ptr<Clip> open(const QString &path, QString *error);
    static bool canOpen(const QString &path);
    static ClipFormat formatOf(const QString &path);
    /// What stands for the whole clip. A CinemaDNG clip is a folder, so for one of its frames it's that folder.
    static QString clipPath(const QString &path);
    /// A file name for a clip: "name.braw" or "name.mov", or only "name" for a CinemaDNG folder.
    static QString fileName(const QString &name, ClipFormat format);
    /// File-dialog filter for clips DarnToc opens.
    static QString openFilter();

    virtual ClipFormat format() const = 0;
    virtual QString path() const = 0;
    virtual quint64 frameCount() const = 0;
    virtual float frameRate() const = 0;
    virtual quint32 width() const = 0;
    virtual quint32 height() const = 0;
    virtual QString cameraType() const = 0;
    virtual QString pipelineName() const = 0;

    virtual bool canPreviewRec709() const = 0;
    /// True if the clip carries a 3D LUT (embedded in the file or from a sidecar) that can be switched on
    /// and off for the preview. The clip itself may have it switched off, as cameras often record it.
    virtual bool hasLUT() const = 0;
    /// The title of that LUT, if it has one.
    virtual QString lutTitle() const { return {}; }
    /// The kind of picture a LUT has to be made for, e.g. "Blackmagic Design Film Gen 5" or "Apple Log 2".
    virtual QString footageType() const = 0;
    virtual bool takesUserLUTs() const = 0;
    /// Sets the LUT for PreviewLook::UserLUT. Only the preview uses it; it's never written to the clip, a
    /// sidecar or a trim. False if it can't be used.
    virtual bool setUserLUT(std::shared_ptr<const LutCube> cube) = 0;
    virtual QString lutMode() const = 0;
    virtual QString rec709Description() const = 0;
    virtual PreviewLook previewLook() const = 0;
    virtual void setPreviewLook(PreviewLook look) = 0;
    /// Extra exposure for decoded preview frames, in stops. Never affects trims.
    float previewExposure() const { return m_previewExposure.load(); }
    void setPreviewExposure(float stops) { m_previewExposure.store(stops); }
    /// Change of white balance for decoded preview frames. Never affects trims.
    WhiteBalance previewWhiteBalance() const { return {m_previewWarmth.load(), m_previewTint.load()}; }
    void setPreviewWhiteBalance(const WhiteBalance &balance)
    {
        m_previewWarmth.store(balance.warmth);
        m_previewTint.store(balance.tint);
    }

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

protected:
    /// Maker and model as one name, without saying the maker twice.
    static QString cameraName(const QString &make, const QString &model);

private:
    std::atomic<float> m_previewExposure{0};
    std::atomic<float> m_previewWarmth{0};
    std::atomic<float> m_previewTint{0};
};
