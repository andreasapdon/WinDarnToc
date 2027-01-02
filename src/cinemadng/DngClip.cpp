#include "cinemadng/DngClip.h"

#include "FileDates.h"
#include "Log.h"
#include "cinemadng/DngPicture.h"
#include "cinemadng/WavFile.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QThreadPool>

#include <cmath>

namespace {

QString tr(const char *text) { return QCoreApplication::translate("DngClip", text); }

/// The standard rate a rate belongs to (within 0.2%), or the rate itself.
double standardRate(double rate)
{
    double closest = rate, nearest = 1e9;
    for (double r : {24000 / 1001.0, 24.0, 25.0, 30000 / 1001.0, 30.0, 48000 / 1001.0, 48.0, 50.0, 60000 / 1001.0, 60.0,
                     100.0, 120000 / 1001.0, 120.0})
        if (std::abs(r - rate) < nearest) {
            nearest = std::abs(r - rate);
            closest = r;
        }
    return nearest / closest < 0.002 ? closest : rate;
}

/// The frame rate in the DNG. Without one, a standard rate that fits the sound's length, or 24.
double rateOf(const DngFile &file, qsizetype frames, double soundSeconds, bool *known)
{
    *known = file.frameRate.has_value();
    if (*known)
        return standardRate(*file.frameRate);
    if (soundSeconds > 1 && frames > 24) {
        const double measured = double(frames) / soundSeconds, rate = standardRate(measured);
        if (rate != measured)
            return rate;
    }
    return 24;
}

QString timecodeText(int number, int quanta, bool drop)
{
    const int day = drop && quanta % 30 == 0 ? quanta * 86400 - quanta / 15 * (1440 - 144) : quanta * 86400;
    int n = ((number % day) + day) % day;
    drop = drop && quanta % 30 == 0;
    if (drop) {
        // Two numbers (four at 60 fps) are skipped every minute except each tenth.
        const int skip = quanta / 15, perMinute = quanta * 60 - skip, perTen = perMinute * 10 + skip;
        const int tens = n / perTen, rest = n % perTen;
        n += skip * 9 * tens + (rest >= skip ? skip * ((rest - skip) / perMinute) : 0);
    }
    const auto two = [](int v) { return QStringLiteral("%1").arg(v, 2, 10, QLatin1Char('0')); };
    const int seconds = n / quanta;
    return two(seconds / 3600) + QLatin1Char(':') + two(seconds / 60 % 60) + QLatin1Char(':') + two(seconds % 60)
           + (drop ? QLatin1Char(';') : QLatin1Char(':')) + two(n % quanta);
}

} // namespace

DngClip::DngClip() = default;
DngClip::~DngClip() = default;

std::shared_ptr<DngClip> DngClip::openDng(const QString &folder, QString *error)
{
    auto sequence = DngSequence::open(folder, error);
    if (!sequence)
        return nullptr;
    auto first = DngFile::open(sequence->pathOf(sequence->frames.first()), error);   // never a gap: the series starts at a file
    if (!first)
        return nullptr;
    std::shared_ptr<DngClip> clip(new DngClip());
    clip->m_sequence = std::move(*sequence);
    clip->m_first = std::move(*first);
    const DngSequence &files = clip->m_sequence;
    const DngFile &dng = clip->m_first;
    const QString camera = cameraName(dng.make, dng.model);
    clip->m_cameraType = camera.isEmpty() ? QStringLiteral("CinemaDNG") : camera + QStringLiteral(" · CinemaDNG");

    // One WAV is normal. If there are more, the first is heard and all of them are trimmed.
    for (const QString &name : files.sounds)
        if ((clip->m_sound = WavFile::open(files.pathOf(name))))
            break;

    bool known = false;
    clip->m_rate = rateOf(dng, files.frames.size(), clip->m_sound ? double(clip->m_sound->sampleCount) / clip->m_sound->sampleRate : 0, &known);
    clip->m_timecodeQuanta = std::max(int(std::lround(clip->m_rate)), 1);
    if (dng.timecode) {
        clip->m_dropFrame = dng.timecode->drop;
        clip->m_timecodeStart = dng.timecode->number(clip->m_timecodeQuanta);
    }

    QVariantMap &info = clip->m_metadata;
    info.insert(QStringLiteral("codec"), QStringLiteral("CinemaDNG %1-bit, %2").arg(dng.bits).arg(dng.compression));
    info.insert(QStringLiteral("resolution"), QStringLiteral("%1 × %2").arg(dng.width).arg(dng.height));
    info.insert(QStringLiteral("frame_rate"), QStringLiteral("%1 fps").arg(clip->m_rate, 0, 'f', 3)
                                                  + (known ? QString() : QLatin1Char(' ') + tr("(not recorded in the clip)")));
    const std::pair<const char *, QString> texts[] = {{"camera_type", camera}, {"lens_type", dng.lens}, {"reel_name", dng.reel},
        {"camera_number", dng.cameraLabel}, {"firmware_version", dng.software}, {"date_recorded", dng.dateTime},
        {"start_timecode", dng.timecode ? clip->timecodeForFrame(0) : QString()}};
    for (const auto &[key, text] : texts)
        if (!text.isEmpty())
            info.insert(QString::fromLatin1(key), text);
    if (files.missing() > 0)
        info.insert(QStringLiteral("missing_frames"), files.missing());

    Log::info(QStringLiteral("CinemaDNG clip: %1, %2 frames (%3 missing), %4x%5, %6 fps%7, audio %8")
                  .arg(dng.compression).arg(files.frames.size()).arg(files.missing()).arg(dng.width).arg(dng.height)
                  .arg(clip->m_rate, 0, 'f', 3).arg(known ? QString() : QStringLiteral(" (assumed)"))
                  .arg(clip->hasAudio() ? QStringLiteral("%1 Hz %2 ch").arg(clip->m_sound->sampleRate).arg(clip->m_sound->channels)
                                        : QStringLiteral("none")));
    return clip;
}

// ---- Frames ----------------------------------------------------------------------------------

QString DngClip::fileOf(quint64 frameIndex) const
{
    qsizetype i = std::min(qsizetype(frameIndex), m_sequence.frames.size() - 1);
    while (i > 0 && m_sequence.frames[i].isEmpty()) i--;
    return m_sequence.pathOf(m_sequence.frames[i]);
}

DngClip::Picture DngClip::picture(quint64 frameIndex)
{
    constexpr int kAhead = 3;
    static QThreadPool readers;   // knows only the files, so a clip can go while they're busy
    readers.setMaxThreadCount(kAhead);

    using Task = std::packaged_task<Picture()>;
    const auto add = [this](qint64 frame) {
        const auto task = std::make_shared<Task>([file = fileOf(quint64(frame))] { return DngPicture::load(file); });
        m_pictures.insert(frame, task->get_future().share());
        return task;
    };
    const qint64 frame = qint64(frameIndex);
    std::shared_ptr<Task> here;
    std::shared_future<Picture> result;
    {
        std::lock_guard<std::mutex> lock(m_pictureLock);
        if (const qint64 step = frame - m_lastFrame; step != 0) {
            // Playing skips a frame now and then. That isn't a new speed, unless it happens twice running.
            if (std::abs(step) > 8)
                m_stride = 0;
            else if (step == m_lastStep || m_stride == 0 || (step > 0) != (m_stride > 0))
                m_stride = step;
            m_lastStep = step;
            m_lastFrame = frame;
            const qint64 end = frame + m_stride * kAhead;
            m_pictures.removeIf([&](auto it) { return it.key() < std::min(frame, end) || it.key() > std::max(frame, end); });
        }
        if (!m_pictures.contains(frame))
            here = add(frame);
        result = m_pictures.value(frame);
        for (int i = 1; i <= kAhead && m_stride != 0; i++)
            if (const qint64 next = frame + m_stride * i; next >= 0 && next < qint64(frameCount()) && !m_pictures.contains(next))
                readers.start([task = add(next)] { (*task)(); });
    }
    if (here)
        (*here)();
    return result.get();
}

void DngClip::decodeFrame(quint64 frameIndex, PreviewScale scale, std::function<void(QImage, QString)> completion)
{
    // The filmstrip's frames are far apart, and mustn't disturb those being played.
    const Picture picture = scale == PreviewScale::Eighth ? DngPicture::load(fileOf(frameIndex)) : this->picture(frameIndex);
    const QImage image = picture ? picture->develop(1 << int(scale), previewExposure(), previewWhiteBalance()) : QImage();
    completion(image, image.isNull() ? tr("DarnToc can't show this kind of DNG, but it can still be trimmed.") : QString());
}

QString DngClip::timecodeForFrame(quint64 frameIndex) const
{
    return timecodeText(m_timecodeStart + int(frameIndex), m_timecodeQuanta, m_dropFrame);
}

void DngClip::readFrameMetadata(quint64 frameIndex, std::function<void(QVariantMap, bool)> completion)
{
    const QString file = fileOf(frameIndex);
    const auto dng = DngFile::open(file, nullptr);
    if (!dng) {
        completion({}, false);
        return;
    }
    QVariantMap info{{QStringLiteral("file"), QFileInfo(file).fileName()}, {QStringLiteral("timecode"), timecodeForFrame(frameIndex)}};
    if (dng->iso) info.insert(QStringLiteral("iso"), *dng->iso);
    if (dng->aperture) info.insert(QStringLiteral("aperture"), QStringLiteral("f/%1").arg(*dng->aperture, 0, 'f', 1));
    if (dng->focalLength) info.insert(QStringLiteral("focal_length"), *dng->focalLength);
    if (const double s = dng->shutterSeconds.value_or(0); s > 0)
        info.insert(QStringLiteral("shutter_value"), s < 1 ? QStringLiteral("1/%1").arg(std::lround(1 / s)) : QStringLiteral("%1 s").arg(s, 0, 'f', 1));
    if (const auto shot = DngPicture::shotBalance(*dng)) {
        info.insert(QStringLiteral("white_balance_kelvin"), std::round(shot->kelvin));
        info.insert(QStringLiteral("white_balance_tint"), std::round(shot->tint) + 0.0);   // never "-0"
    }
    completion(info, true);
}

// ---- Sound -----------------------------------------------------------------------------------

bool DngClip::hasAudio() const { return m_sound && m_sound->sampleCount > 0; }
quint32 DngClip::audioSampleRate() const { return m_sound ? quint32(m_sound->sampleRate) : 0; }
quint32 DngClip::audioChannelCount() const { return m_sound ? quint32(std::min(m_sound->channels, 2)) : 0; }   // more are mixed to stereo
quint32 DngClip::audioBitDepth() const { return m_sound ? quint32(m_sound->bitDepth) : 0; }
quint64 DngClip::audioSampleCount() const { return m_sound ? quint64(m_sound->sampleCount) : 0; }

bool DngClip::readAudio(qint64 startSample, quint32 maxFrames, AudioChunk *out)
{
    if (!m_sound || !out)
        return false;
    std::lock_guard<std::mutex> lock(m_soundLock);
    std::vector<float> samples = m_sound->read(startSample, maxFrames);
    const size_t channels = size_t(m_sound->channels), frames = samples.size() / channels;
    if (channels > 2) {
        // Odd channels to the left, even to the right.
        for (size_t i = 0; i < frames; i++) {
            const float *from = samples.data() + i * channels;
            float sums[2] = {};
            for (size_t c = 0; c < channels; c++) sums[c % 2] += from[c];
            samples[i * 2] = sums[0] / float((channels + 1) / 2);
            samples[i * 2 + 1] = sums[1] / float(channels / 2);
        }
        samples.resize(frames * 2);
    }
    out->channels = audioChannelCount();
    out->frames = quint32(frames);
    out->interleaved = std::move(samples);
    return frames > 0;
}

// ---- Trim ------------------------------------------------------------------------------------

bool DngClip::trim(const QString &source, const QString &destination, quint64 startFrame, quint64 frameCount,
                   const std::function<void()> &made, const std::function<void(double)> &progress,
                   const std::function<void(const QString &)> &log, QString *error)
{
    const auto clip = openDng(source, error);
    if (!clip)
        return false;
    const DngSequence &sequence = clip->m_sequence;
    if (frameCount == 0 || startFrame >= clip->frameCount() || frameCount > clip->frameCount() - startFrame) {
        *error = tr("That range is outside the clip.");
        return false;
    }
    const QStringList names = sequence.frames.mid(qsizetype(startFrame), qsizetype(frameCount));
    if (names.first().isEmpty() || names.last().isEmpty()) {
        *error = tr("the first or last frame of this range is missing from the clip. Move In or Out by a frame");
        return false;
    }

    if (!QDir().mkdir(destination)) {   // also if it's there already
        *error = tr("can't make the folder %1").arg(QFileInfo(destination).fileName());
        return false;
    }
    made();
    const QDir folder(destination);
    for (qsizetype i = 0; i < names.size(); i++) {
        if (names[i].isEmpty())
            continue;
        QFile from(sequence.pathOf(names[i]));
        const QString to = folder.filePath(names[i]);
        if (!from.copy(to)) {
            *error = QStringLiteral("%1: %2").arg(names[i], from.errorString());
            return false;
        }
        if (QFileInfo(to).size() != QFileInfo(from.fileName()).size()) {
            *error = tr("%1 wasn't copied completely.").arg(names[i]);
            return false;
        }
        // A copy is created now as far as Windows is concerned; the frame wasn't.
        const FileDates::Dates dates = FileDates::read(from.fileName());
        QString dateError;
        if (!FileDates::set(to, dates, &dateError) && i == 0)
            log(QStringLiteral("Couldn't keep the file dates: %1").arg(dateError));
        progress(double(i + 1) / double(names.size()));
    }
    if (const qsizetype missing = names.count(QString()); missing > 0)
        log(QStringLiteral("%1 frames in this range are missing from the source").arg(missing));

    // 23.976 is really 24000/1001; over a long clip the difference is audible.
    const double ntsc = std::round(clip->m_rate * 1.001);
    const double rate = std::abs(clip->m_rate - ntsc / 1.001) < 0.002 ? ntsc * 1000 / 1001 : std::round(clip->m_rate * 1000) / 1000;
    for (const QString &name : sequence.sounds) {
        qint64 written = 0;
        if (!WavFile::cut(sequence.pathOf(name), folder.filePath(name), double(startFrame) / rate, double(startFrame + frameCount) / rate, &written, error))
            return false;
        log(QStringLiteral("Sound %1: %2 samples").arg(name).arg(written));
    }
    return true;
}
