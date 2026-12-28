#include "prores/ProResClip.h"

#include "Log.h"
#include "prores/MovTrim.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QThreadPool>
#include <QTransform>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/timecode.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

namespace {

QString tr(const char *text) { return QCoreApplication::translate("ProResClip", text); }

QString averror(int code)
{
    char buffer[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, buffer, sizeof buffer);
    return QString::fromUtf8(buffer);
}

QByteArray ffPath(const QString &path) { return QDir::toNativeSeparators(path).toUtf8(); }

QString fourCC(uint32_t tag)
{
    QString s;
    for (int i = 0; i < 4; i++)
        s += QChar(char((tag >> (8 * i)) & 0xFF));
    return s;
}

QString proResName(const QString &tag)
{
    static const QHash<QString, QString> names{
        {QStringLiteral("apco"), QStringLiteral("ProRes 422 Proxy")}, {QStringLiteral("apcs"), QStringLiteral("ProRes 422 LT")},
        {QStringLiteral("apcn"), QStringLiteral("ProRes 422")},       {QStringLiteral("apch"), QStringLiteral("ProRes 422 HQ")},
        {QStringLiteral("ap4h"), QStringLiteral("ProRes 4444")},      {QStringLiteral("ap4x"), QStringLiteral("ProRes 4444 XQ")},
        {QStringLiteral("aprn"), QStringLiteral("ProRes RAW")},       {QStringLiteral("aprh"), QStringLiteral("ProRes RAW HQ")}};
    return names.value(tag);
}

QString codecDescription(const AVCodecParameters *par)
{
    const QString tag = fourCC(par->codec_tag);
    if (tag == QLatin1String("avc1") || tag == QLatin1String("avc3") || par->codec_id == AV_CODEC_ID_H264)
        return QStringLiteral("H.264");
    if (tag == QLatin1String("hvc1") || tag == QLatin1String("hev1") || par->codec_id == AV_CODEC_ID_HEVC)
        return QStringLiteral("HEVC (H.265)");
    return QStringLiteral("“%1”").arg(tag.trimmed().isEmpty() ? QString::fromLatin1(avcodec_get_name(par->codec_id)) : tag);
}

/// The standard rate a measured rate belongs to (within 0.2%), or the measured rate itself. Phone apps
/// stamp frames on a coarse clock, so a 25 fps clip measures as e.g. 1490500/59613 (25.003) fps.
AVRational standardRate(AVRational measured)
{
    static const AVRational rates[] = {{24000, 1001}, {24, 1}, {25, 1}, {30000, 1001}, {30, 1}, {48000, 1001},
                                       {48, 1}, {50, 1}, {60000, 1001}, {60, 1}, {100, 1}, {120000, 1001}, {120, 1}};
    const double m = av_q2d(measured);
    const AVRational *best = nullptr;
    for (const AVRational &r : rates)
        if (!best || std::fabs(av_q2d(r) - m) < std::fabs(av_q2d(*best) - m))
            best = &r;
    return best && std::fabs(av_q2d(*best) - m) / av_q2d(*best) < 0.002 ? *best : measured;
}

bool isPcm(AVCodecID id)
{
    const AVCodecDescriptor *desc = avcodec_descriptor_get(id);
    return desc && QByteArray(desc->name).startsWith("pcm_") && av_get_exact_bits_per_sample(id) > 0;
}

/// Maker and model as one name. Some apps already start the model with the maker ("Apple" +
/// "Apple iPhone 17 Pro", "Blackmagic Design" + "Blackmagic Pocket…"); don't say it twice.
QString cameraName(const QString &make, const QString &model)
{
    const QString maker = make.simplified(), name = model.simplified();
    const auto firstWord = [](const QString &s) { return s.section(QLatin1Char(' '), 0, 0); };
    if (!maker.isEmpty() && firstWord(maker).compare(firstWord(name), Qt::CaseInsensitive) == 0)
        return name;
    return QStringList{maker, name}.join(QLatin1Char(' ')).trimmed();
}

/// Degrees clockwise to rotate the decoded picture so it displays upright (iPhone portrait clips).
int displayRotation(const AVStream *st)
{
    const AVPacketSideData *sd = av_packet_side_data_get(st->codecpar->coded_side_data, st->codecpar->nb_coded_side_data,
                                                        AV_PKT_DATA_DISPLAYMATRIX);
    if (!sd || sd->size < 9 * 4)
        return 0;
    const double angle = av_display_rotation_get(reinterpret_cast<const int32_t *>(sd->data));
    if (std::isnan(angle))
        return 0;
    int degrees = int(std::lround(-angle)) % 360;   // av_display_rotation_get is counter-clockwise
    if (degrees < 0)
        degrees += 360;
    return degrees;
}

QString timecodeString(const AVStream *video, const AVFormatContext *fmt)
{
    if (const AVDictionaryEntry *e = av_dict_get(video->metadata, "timecode", nullptr, 0))
        return QString::fromUtf8(e->value);
    for (unsigned i = 0; i < fmt->nb_streams; i++)
        if (const AVDictionaryEntry *e = av_dict_get(fmt->streams[i]->metadata, "timecode", nullptr, 0))
            return QString::fromUtf8(e->value);
    if (const AVDictionaryEntry *e = av_dict_get(fmt->metadata, "timecode", nullptr, 0))
        return QString::fromUtf8(e->value);
    return {};
}

/// "+27.5831-151.9795+000.000/" → "27.5831000 -151.9795000"
QString locationFromISO6709(const QString &s)
{
    QList<double> numbers;
    QString current;
    for (const QChar ch : s) {
        if ((ch == QLatin1Char('+') || ch == QLatin1Char('-') || ch == QLatin1Char('/')) && !current.isEmpty()) {
            bool ok = false;
            const double d = current.toDouble(&ok);
            if (ok) numbers << d;
            current.clear();
        }
        if (ch != QLatin1Char('/')) current += ch;
    }
    if (numbers.size() < 2)
        return {};
    return QStringLiteral("%1 %2").arg(numbers[0], 0, 'f', 7).arg(numbers[1], 0, 'f', 7);
}

/// The log curve named in the video track's description ("logs" atom, written by iPhones), which FFmpeg
/// doesn't pass on, e.g. "com.apple.apple-wide-gamut.apple-log". Empty if there is none.
QString logCurveName(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const auto u32 = [](const char *p) { return qFromBigEndian<quint32>(p); };

    QByteArray moov;
    for (qint64 at = 0; at + 8 <= file.size() && file.seek(at);) {
        const QByteArray header = file.read(16);
        if (header.size() < 8)
            return {};
        qint64 size = u32(header.constData());
        if (size == 1 && header.size() == 16)
            size = qint64(qFromBigEndian<quint64>(header.constData() + 8));
        else if (size == 0)
            size = file.size() - at;
        if (size < 8)
            return {};
        if (header.mid(4, 4) == "moov") {
            if (size > 200'000'000 || !file.seek(at))
                return {};
            moov = file.read(size);
            break;
        }
        at += size;
    }

    constexpr qsizetype kVideoEntryHeader = 86;   // sample entry fields before its child atoms
    for (qsizetype at = moov.indexOf("stsd"); at >= 0; at = moov.indexOf("stsd", at + 4)) {
        const qsizetype entry = at + 12;   // type, version and flags, entry count
        if (entry + kVideoEntryHeader > moov.size() || moov.mid(entry + 4, 2) != "ap")
            continue;
        const qsizetype end = std::min<qsizetype>(entry + u32(moov.constData() + entry), moov.size());
        for (qsizetype child = entry + kVideoEntryHeader; child + 8 <= end;) {
            const qsizetype size = u32(moov.constData() + child);
            if (size < 8 || child + size > end)
                break;
            if (moov.mid(child + 4, 4) == "logs")
                return QString::fromLatin1(moov.mid(child + 8, size - 8)).remove(QChar(0)).trimmed();
            child += size;
        }
    }
    return {};
}

/// The kind of picture a LUT has to be made for, from the file's colour tags. Footage tagged Rec.709 may
/// still hold log: some apps and recorders tag it that way.
QString footageTypeOf(const QString &logCurve, AVColorTransferCharacteristic transfer)
{
    if (logCurve == QLatin1String("com.apple.rec2020.apple-log"))
        return QStringLiteral("Apple Log");
    if (!logCurve.isEmpty())
        return logCurve.contains(QLatin1String("apple-log")) ? QStringLiteral("Apple Log 2") : logCurve;
    switch (transfer) {
    case AVCOL_TRC_BT709:        return QStringLiteral("ProRes Rec.709");
    case AVCOL_TRC_ARIB_STD_B67: return QStringLiteral("ProRes HLG");
    case AVCOL_TRC_SMPTE2084:    return QStringLiteral("ProRes PQ");
    default:                     return QStringLiteral("ProRes");
    }
}

struct Input
{
    AVFormatContext *fmt = nullptr;
    ~Input() { if (fmt) avformat_close_input(&fmt); }
    bool open(const QString &path, QString *error)
    {
        int r = avformat_open_input(&fmt, ffPath(path).constData(), nullptr, nullptr);
        if (r >= 0)
            r = avformat_find_stream_info(fmt, nullptr);
        if (r < 0 && error)
            *error = tr("Could not open %1 (%2)").arg(QFileInfo(path).fileName(), averror(r));
        return r >= 0;
    }
};

} // namespace

// How a decoded frame's values relate to light. FFmpeg hands over ProRes RAW still log-encoded (Apple Log,
// measured against AVFoundation's linear decode of an iPhone 17 Pro clip), without labelling it. Apple Log 2
// uses the same curve as Apple Log, with wider primaries.
enum class Curve { Display, Linear, AppleLog };

static double toLinear(double v, Curve curve)
{
    switch (curve) {
    case Curve::Linear: return v;
    case Curve::AppleLog:   // Apple Log Profile White Paper
        return v >= 0.20855 ? std::exp2((v - 0.69336945) / 0.08550479) - 0.00964052
                            : std::sqrt(std::max(v, 0.0) / 47.28711236) - 0.05641088;
    case Curve::Display: break;
    }
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

static double fromLinear(double v, Curve curve)
{
    switch (curve) {
    case Curve::Linear: return v;
    case Curve::AppleLog:
        if (v >= 0.01)
            return 0.08550479 * std::log2(v + 0.00964052) + 0.69336945;
        return v > -0.05641088 ? 47.28711236 * (v + 0.05641088) * (v + 0.05641088) : 0.0;
    case Curve::Display: break;
    }
    return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
}

/// What each 16-bit value becomes when the picture is brightened or darkened by `stops`, in linear light.
static std::vector<float> exposureTable(float stops, Curve curve)
{
    const double gain = std::exp2(double(stops));
    std::vector<float> table(65536);
    for (int i = 0; i < 65536; i++) {
        const double v = i / 65535.0;
        table[size_t(i)] = float(stops == 0 ? v : fromLinear(toLinear(v, curve) * gain, curve));
    }
    return table;
}

/// What each 16-bit value amounts to in linear light, for LinearMix.
static std::vector<float> linearTable(Curve curve)
{
    std::vector<float> table(65536);
    for (int i = 0; i < 65536; i++)
        table[size_t(i)] = float(toLinear(i / 65535.0, curve));
    return table;
}

/// Exposure and white balance together.
static LinearMix linearMix(float stops, const WhiteBalance &balance, Curve curve, WhiteBalance::Primaries primaries)
{
    LinearMix mix;
    const WhiteBalance::Matrix m = balance.matrix(primaries);
    const double gain = std::exp2(double(stops));
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            mix.matrix[size_t(r * 3 + c)] = float(m[r][c] * gain);
    const double low = toLinear(0, curve), high = toLinear(1, curve);
    mix.low = float(low);
    mix.high = float(high);
    mix.encoded.resize(LinearMix::kEncodedSize);
    for (int i = 0; i < LinearMix::kEncodedSize; i++) {
        const double t = double(i) / (LinearMix::kEncodedSize - 1);
        mix.encoded[size_t(i)] = float(fromLinear(low + (high - low) * t * t * t * t, curve));
    }
    return mix;
}

struct ProResClip::Impl
{
    // Video (preview) reader
    Input video;
    int videoIndex = -1;
    AVCodecContext *decoder = nullptr;
    SwsContext *sws = nullptr;
    std::vector<int64_t> frameTimestamps;   // presentation time of each frame, in the video stream's time base
    int64_t videoStart = 0;                 // time of frame 0, video time base
    AVRational videoTimeBase{1, 1};
    AVRational videoRate{25, 1};
    AVTimecode timecode{};
    bool hasTimecode = false;
    std::vector<float> exposureTable;       // the last one made, and what for
    float exposureTableStops = 0;
    Curve exposureTableCurve = Curve::Display;
    std::vector<float> linearTable;         // the same, for a change of white balance
    LinearMix mix;
    float mixStops = 0;
    WhiteBalance mixBalance;
    Curve mixCurve = Curve::Display;
    WhiteBalance::Primaries mixPrimaries = WhiteBalance::Primaries::Rec709;

    // Audio reader (its own file handle, so playback doesn't disturb the preview)
    Input audio;
    int audioIndex = -1;
    AVCodecContext *audioDecoder = nullptr;
    SwrContext *swr = nullptr;
    std::deque<float> pending;   // interleaved, starting at pendingStart (samples from video frame 0)
    qint64 pendingStart = 0;
    bool audioFinished = false;
    bool audioOpen = false;

    ~Impl()
    {
        if (decoder) avcodec_free_context(&decoder);
        if (sws) sws_freeContext(sws);
        if (audioDecoder) avcodec_free_context(&audioDecoder);
        if (swr) swr_free(&swr);
    }
};

ProResClip::ProResClip() : d(std::make_unique<Impl>()) {}
ProResClip::~ProResClip() = default;

std::shared_ptr<ProResClip> ProResClip::openProRes(const QString &path, QString *error)
{
    std::shared_ptr<ProResClip> clip(new ProResClip());
    if (!clip->init(path, error))
        return nullptr;
    return clip;
}

bool ProResClip::init(const QString &path, QString *error)
{
    m_path = path;
    if (!d->video.open(path, error))
        return false;
    AVFormatContext *fmt = d->video.fmt;
    d->videoIndex = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (d->videoIndex < 0) {
        if (error) *error = tr("This file has no video track.");
        return false;
    }
    AVStream *st = fmt->streams[d->videoIndex];
    const AVCodecParameters *par = st->codecpar;
    const QString tag = fourCC(par->codec_tag);
    m_codecName = proResName(tag);
    if (m_codecName.isEmpty() && par->codec_id == AV_CODEC_ID_PRORES)
        m_codecName = QStringLiteral("ProRes");
    if (m_codecName.isEmpty()) {
        if (error) *error = tr("This .mov is %1, not ProRes. DarnToc can only cut ProRes (or Blackmagic RAW) losslessly at any frame.")
                                .arg(codecDescription(par));
        return false;
    }

    m_isRaw = m_codecName.contains(QLatin1String("RAW"));
    m_footageType = m_isRaw ? QStringLiteral("ProRes RAW") : footageTypeOf(logCurveName(path), par->color_trc);
    m_isAppleLog = m_footageType.startsWith(QLatin1String("Apple Log"));

    d->videoTimeBase = st->time_base;
    d->videoRate = st->avg_frame_rate.num > 0 ? st->avg_frame_rate : st->r_frame_rate;
    if (d->videoRate.num <= 0 || d->videoRate.den <= 0) {
        if (error) *error = tr("This file's frame rate can't be read.");
        return false;
    }
    d->videoRate = standardRate(d->videoRate);
    m_frameRate = float(av_q2d(d->videoRate));

    // Every frame's time, from the file's sample table (exact, including variable timing).
    const int entries = avformat_index_get_entries_count(st);
    for (int i = 0; i < entries; i++)
        if (const AVIndexEntry *e = avformat_index_get_entry(st, i); e && !(e->flags & AVINDEX_DISCARD_FRAME))
            d->frameTimestamps.push_back(e->timestamp);
    std::sort(d->frameTimestamps.begin(), d->frameTimestamps.end());
    if (d->frameTimestamps.empty()) {
        if (error) *error = tr("This file's video frames can't be read.");
        return false;
    }
    m_frameCount = d->frameTimestamps.size();
    d->videoStart = d->frameTimestamps.front();

    m_rotation = displayRotation(st);
    m_width = quint32(m_rotation % 180 == 0 ? par->width : par->height);
    m_height = quint32(m_rotation % 180 == 0 ? par->height : par->width);

    // Decoder: slice threads only, so a frame comes back as soon as its packet goes in.
    const AVCodec *codec = avcodec_find_decoder(par->codec_id);
    d->decoder = codec ? avcodec_alloc_context3(codec) : nullptr;
    if (!d->decoder || avcodec_parameters_to_context(d->decoder, par) < 0) {
        if (error) *error = tr("This frame can't be decoded.");
        return false;
    }
    d->decoder->thread_count = 0;
    d->decoder->thread_type = FF_THREAD_SLICE;
    if (avcodec_open2(d->decoder, codec, nullptr) < 0) {
        if (error) *error = tr("This frame can't be decoded.");
        return false;
    }

    // Timecode of frame 0 (or 00:00:00:00 if the clip has none).
    const QString tc = timecodeString(st, fmt);
    if (!tc.isEmpty() && av_timecode_init_from_string(&d->timecode, d->videoRate, tc.toUtf8().constData(), nullptr) == 0)
        d->hasTimecode = true;
    else
        av_timecode_init(&d->timecode, d->videoRate, 0, 0, nullptr);

    // Metadata, named like the Mac version.
    QString make, model;
    m_metadata.insert(QStringLiteral("codec"), QStringLiteral("Apple ") + m_codecName);
    const AVDictionaryEntry *e = nullptr;
    while ((e = av_dict_get(fmt->metadata, "", e, AV_DICT_IGNORE_SUFFIX))) {
        const QString raw = QString::fromUtf8(e->key);
        const QString value = QString::fromUtf8(e->value);
        QString key = raw.section(QLatin1Char('.'), -1).replace(QLatin1Char('-'), QLatin1Char('_'));
        const QString lower = key.toLower();
        if (lower == QLatin1String("make")) { make = value; continue; }
        if (lower == QLatin1String("model")) { model = value; continue; }
        if (lower == QLatin1String("major_brand") || lower == QLatin1String("minor_version") || lower == QLatin1String("compatible_brands"))
            continue;
        if (lower == QLatin1String("iso6709") || raw.contains(QLatin1String("location"), Qt::CaseInsensitive)) {
            const QString loc = locationFromISO6709(value);
            if (!loc.isEmpty()) m_metadata.insert(QStringLiteral("location"), loc);
            continue;
        }
        if (lower == QLatin1String("creation_time") || lower == QLatin1String("creationdate"))
            key = QStringLiteral("date_recorded");
        if (!m_metadata.contains(key))
            m_metadata.insert(key, value);
    }
    m_cameraType = cameraName(make, model);
    if (!m_cameraType.isEmpty())
        m_metadata.insert(QStringLiteral("camera_type"), m_cameraType);
    m_cameraType = m_cameraType.isEmpty() ? m_codecName : m_cameraType + QStringLiteral(" · ") + m_codecName;
    if (const char *name = av_color_primaries_name(par->color_primaries); name && par->color_primaries != AVCOL_PRI_UNSPECIFIED)
        m_metadata.insert(QStringLiteral("colour_primaries"), QString::fromLatin1(name));
    if (const char *name = av_color_transfer_name(par->color_trc); name && par->color_trc != AVCOL_TRC_UNSPECIFIED)
        m_metadata.insert(QStringLiteral("transfer_function"), QString::fromLatin1(name));
    if (const char *name = av_color_space_name(par->color_space); name && par->color_space != AVCOL_SPC_UNSPECIFIED)
        m_metadata.insert(QStringLiteral("ycbcr_matrix"), QString::fromLatin1(name));
    if (d->hasTimecode)
        m_metadata.insert(QStringLiteral("start_timecode"), timecodeForFrame(0));
    m_metadata.insert(QStringLiteral("frame_rate"), QStringLiteral("%1 fps").arg(av_q2d(d->videoRate), 0, 'f', 3));
    m_metadata.insert(QStringLiteral("resolution"), QStringLiteral("%1 × %2").arg(m_width).arg(m_height));

    // Audio: the first audio track; sample 0 lines up with video frame 0. Preview mixes to mono or stereo.
    const int audioIndex = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (audioIndex >= 0) {
        const AVStream *ast = fmt->streams[audioIndex];
        const int channels = ast->codecpar->ch_layout.nb_channels;
        if (ast->codecpar->sample_rate > 0 && channels > 0) {
            m_hasAudio = true;
            d->audioIndex = audioIndex;
            m_audioSampleRate = quint32(ast->codecpar->sample_rate);
            m_audioChannels = quint32(qMin(channels, 2));
            // Compressed audio (AAC from an iPhone, say) has no bit depth; the 16 its file header gives means nothing.
            m_audioBitDepth = !isPcm(ast->codecpar->codec_id) ? 0
                            : quint32(ast->codecpar->bits_per_raw_sample > 0 ? ast->codecpar->bits_per_raw_sample
                                                                             : ast->codecpar->bits_per_coded_sample);
            const double videoStartSec = d->videoStart * av_q2d(d->videoTimeBase);
            const double audioStartSec = ast->start_time != AV_NOPTS_VALUE ? ast->start_time * av_q2d(ast->time_base) : 0;
            const double audioSec = ast->duration != AV_NOPTS_VALUE ? ast->duration * av_q2d(ast->time_base)
                                                                     : fmt->duration / double(AV_TIME_BASE);
            m_audioSampleCount = quint64(std::max(0.0, std::round((audioStartSec + audioSec - videoStartSec) * m_audioSampleRate)));
        }
    }

    Log::info(QStringLiteral("ProRes clip: %1, %2 frames, %3x%4, %5 fps, rotation %6, audio %7, footage %8")
                  .arg(m_codecName).arg(m_frameCount).arg(m_width).arg(m_height).arg(double(m_frameRate), 0, 'f', 3)
                  .arg(m_rotation).arg(m_hasAudio ? QStringLiteral("%1 Hz %2 ch").arg(m_audioSampleRate).arg(m_audioChannels)
                                                  : QStringLiteral("none"))
                  .arg(m_footageType));
    return true;
}

// ---- Frames ----------------------------------------------------------------------------------

QString ProResClip::timecodeForFrame(quint64 frameIndex) const
{
    // Timecode is a clock: a frame's timecode comes from when it starts, not from counting frames.
    // With uneven frame timing (phones) the two differ by up to a frame or so, and an NLE syncing by
    // timecode places sound by time. Same rule as MovTrim uses for exported trims.
    int frames = int(frameIndex);
    if (frameIndex < d->frameTimestamps.size()) {
        const double seconds = double(d->frameTimestamps[size_t(frameIndex)] - d->videoStart) * av_q2d(d->videoTimeBase);
        frames = int(std::llround(seconds * av_q2d(d->timecode.rate)));
    }
    char buffer[AV_TIMECODE_STR_SIZE] = {};
    av_timecode_make_string(&d->timecode, buffer, frames);
    return QString::fromLatin1(buffer);
}

void ProResClip::readFrameMetadata(quint64 frameIndex, std::function<void(QVariantMap, bool)> completion)
{
    // ProRes has no per-frame camera metadata.
    completion({{QStringLiteral("timecode"), timecodeForFrame(frameIndex)}}, true);
}

bool ProResClip::setUserLUT(std::shared_ptr<const LutCube> cube)
{
    if (!takesUserLUTs() || !cube)
        return false;
    std::lock_guard<std::mutex> lock(m_lutLock);
    m_userLUT = std::move(cube);
    return true;
}

void ProResClip::decodeFrame(quint64 frameIndex, PreviewScale scale, std::function<void(QImage, QString)> completion)
{
    QString error;
    const QImage image = decodeFrameSync(frameIndex, scale, &error);
    completion(image, image.isNull() ? (error.isEmpty() ? tr("This frame can't be decoded.") : error) : QString());
}

QImage ProResClip::decodeFrameSync(quint64 frameIndex, PreviewScale scale, QString *error)
{
    std::lock_guard<std::mutex> lock(m_videoLock);
    if (frameIndex >= m_frameCount)
        return {};
    AVFormatContext *fmt = d->video.fmt;
    const int64_t target = d->frameTimestamps[size_t(frameIndex)];
    int r = av_seek_frame(fmt, d->videoIndex, target, AVSEEK_FLAG_BACKWARD);
    if (r < 0) {
        if (error) *error = averror(r);
        return {};
    }
    avcodec_flush_buffers(d->decoder);

    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    QImage image;
    bool sent = false;
    while (!sent && (r = av_read_frame(fmt, pkt)) >= 0) {
        if (pkt->stream_index == d->videoIndex && pkt->pts >= target) {
            sent = true;
            r = avcodec_send_packet(d->decoder, pkt);
            if (r >= 0) {
                avcodec_send_packet(d->decoder, nullptr);   // drain: ProRes has no reordering
                r = avcodec_receive_frame(d->decoder, frame);
            }
        }
        av_packet_unref(pkt);
    }
    if (sent && r >= 0) {
        const float stops = previewExposure();
        const WhiteBalance balance = previewWhiteBalance();
        std::shared_ptr<const LutCube> lut;
        if (previewLook() == PreviewLook::UserLUT) {
            std::lock_guard<std::mutex> lutLock(m_lutLock);
            lut = m_userLUT;
        }
        const bool process = stops != 0 || !balance.isNone() || lut;   // in 16 bits, so brightened shadows and log don't band
        const int divisor = 1 << int(scale);
        const int w = std::max(frame->width / divisor, 2), h = std::max(frame->height / divisor, 2);
        d->sws = sws_getCachedContext(d->sws, frame->width, frame->height, AVPixelFormat(frame->format), w, h,
                                      process ? AV_PIX_FMT_RGBA64LE : AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (d->sws) {
            const int space = frame->colorspace == AVCOL_SPC_UNSPECIFIED ? SWS_CS_ITU709 : int(frame->colorspace);
            const int *coeffs = sws_getCoefficients(space);
            const int srcRange = frame->color_range == AVCOL_RANGE_JPEG ? 1 : 0;
            sws_setColorspaceDetails(d->sws, coeffs, srcRange, sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
            image = QImage(w, h, process ? QImage::Format_RGBA64 : QImage::Format_RGBA8888);
            uint8_t *dst[4] = {image.bits(), nullptr, nullptr, nullptr};
            int dstStride[4] = {int(image.bytesPerLine()), 0, 0, 0};
            sws_scale(d->sws, frame->data, frame->linesize, 0, frame->height, dst, dstStride);
            if (process) {
                const Curve curve = frame->color_trc == AVCOL_TRC_LINEAR ? Curve::Linear
                                    : m_isRaw || m_isAppleLog ? Curve::AppleLog : Curve::Display;
                if (balance.isNone()) {
                    if (d->exposureTable.empty() || d->exposureTableStops != stops || d->exposureTableCurve != curve) {
                        d->exposureTable = exposureTable(stops, curve);
                        d->exposureTableStops = stops;
                        d->exposureTableCurve = curve;
                    }
                    image = renderPreview(image, d->exposureTable, nullptr, lut.get());
                } else {
                    const auto primaries = curve == Curve::AppleLog || frame->color_primaries == AVCOL_PRI_BT2020
                                               ? WhiteBalance::Primaries::Rec2020 : WhiteBalance::Primaries::Rec709;
                    if (d->linearTable.empty() || d->mixCurve != curve)
                        d->linearTable = linearTable(curve);
                    if (d->mix.encoded.empty() || d->mixStops != stops || d->mixBalance != balance
                        || d->mixCurve != curve || d->mixPrimaries != primaries) {
                        d->mix = linearMix(stops, balance, curve, primaries);
                        d->mixStops = stops;
                        d->mixBalance = balance;
                        d->mixCurve = curve;
                        d->mixPrimaries = primaries;
                    }
                    image = renderPreview(image, d->linearTable, &d->mix, lut.get());
                }
            }
            if (m_rotation != 0)
                image = image.transformed(QTransform().rotate(m_rotation));
        }
    } else if (error) {
        *error = r < 0 && r != AVERROR_EOF ? averror(r) : tr("This frame can't be decoded.");
    }
    av_frame_free(&frame);
    av_packet_free(&pkt);
    return image;
}

// ---- Audio -----------------------------------------------------------------------------------

/// Must hold m_audioLock. Positions the audio reader a little before `sample`.
bool ProResClip::restartAudio(qint64 sample)
{
    if (!d->audioOpen) {
        if (!d->audio.open(m_path, nullptr))
            return false;
        const AVStream *ast = d->audio.fmt->streams[d->audioIndex];
        const AVCodec *codec = avcodec_find_decoder(ast->codecpar->codec_id);
        d->audioDecoder = codec ? avcodec_alloc_context3(codec) : nullptr;
        if (!d->audioDecoder || avcodec_parameters_to_context(d->audioDecoder, ast->codecpar) < 0
            || avcodec_open2(d->audioDecoder, codec, nullptr) < 0)
            return false;
        AVChannelLayout outLayout;
        av_channel_layout_default(&outLayout, int(m_audioChannels));
        if (swr_alloc_set_opts2(&d->swr, &outLayout, AV_SAMPLE_FMT_FLT, int(m_audioSampleRate),
                                &d->audioDecoder->ch_layout, d->audioDecoder->sample_fmt, d->audioDecoder->sample_rate, 0, nullptr) < 0
            || swr_init(d->swr) < 0)
            return false;
        for (unsigned i = 0; i < d->audio.fmt->nb_streams; i++)
            d->audio.fmt->streams[i]->discard = int(i) == d->audioIndex ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
        d->audioOpen = true;
    }
    const AVStream *ast = d->audio.fmt->streams[d->audioIndex];
    // Start a little early; samples before the request are dropped by position.
    const double seconds = std::max(double(sample) / m_audioSampleRate - 0.05, 0.0) + d->videoStart * av_q2d(d->videoTimeBase);
    const int64_t ts = int64_t(seconds / av_q2d(ast->time_base));
    if (av_seek_frame(d->audio.fmt, d->audioIndex, ts, AVSEEK_FLAG_BACKWARD) < 0)
        return false;
    avcodec_flush_buffers(d->audioDecoder);
    swr_init(d->swr);
    d->pending.clear();
    d->pendingStart = -1;
    d->audioFinished = false;
    return true;
}

bool ProResClip::readAudio(qint64 startSample, quint32 maxFrames, AudioChunk *out)
{
    if (!m_hasAudio || maxFrames == 0 || startSample < 0 || quint64(startSample) >= m_audioSampleCount || !out)
        return false;
    std::lock_guard<std::mutex> lock(m_audioLock);
    const int channels = int(m_audioChannels);
    const auto pendingEnd = [&] { return d->pendingStart + qint64(d->pending.size() / size_t(channels)); };
    if (!d->audioOpen || d->pendingStart < 0 || startSample < d->pendingStart || startSample > pendingEnd() + m_audioSampleRate) {
        if (!restartAudio(startSample))
            return false;
    }

    // Decode until the request is covered (or the audio ends).
    const qint64 wantEnd = startSample + maxFrames;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    const AVStream *ast = d->audio.fmt->streams[d->audioIndex];
    while ((d->pendingStart < 0 || pendingEnd() < wantEnd) && !d->audioFinished) {
        const int r = av_read_frame(d->audio.fmt, pkt);
        if (r < 0) {
            d->audioFinished = true;
            break;
        }
        if (pkt->stream_index == d->audioIndex && avcodec_send_packet(d->audioDecoder, pkt) >= 0) {
            while (avcodec_receive_frame(d->audioDecoder, frame) >= 0) {
                if (d->pendingStart < 0 && frame->pts != AV_NOPTS_VALUE) {
                    // Position this frame by its own timestamp, relative to video frame 0.
                    const double sec = frame->pts * av_q2d(ast->time_base) - d->videoStart * av_q2d(d->videoTimeBase);
                    d->pendingStart = qint64(std::llround(sec * m_audioSampleRate));
                }
                std::vector<float> converted(size_t(frame->nb_samples + 256) * channels);
                uint8_t *dst[1] = {reinterpret_cast<uint8_t *>(converted.data())};
                const int n = swr_convert(d->swr, dst, frame->nb_samples + 256,
                                          const_cast<const uint8_t **>(frame->extended_data), frame->nb_samples);
                if (n > 0)
                    d->pending.insert(d->pending.end(), converted.begin(), converted.begin() + size_t(n) * channels);
                if (d->pendingStart < 0)
                    d->pendingStart = 0;
            }
        }
        av_packet_unref(pkt);
    }
    av_frame_free(&frame);
    av_packet_free(&pkt);

    // Drop what's before the request (or pad with silence if the audio starts after it).
    if (d->pendingStart < 0)
        return false;
    if (startSample > d->pendingStart) {
        const size_t skip = std::min(size_t(startSample - d->pendingStart) * channels, d->pending.size());
        d->pending.erase(d->pending.begin(), d->pending.begin() + qint64(skip));
        d->pendingStart += qint64(skip / size_t(channels));
    }
    out->channels = quint32(channels);
    out->interleaved.clear();
    if (startSample < d->pendingStart) {
        const qint64 gap = std::min<qint64>(d->pendingStart - startSample, maxFrames);
        out->interleaved.assign(size_t(gap) * channels, 0.0f);
    }
    const size_t room = size_t(maxFrames) * channels - out->interleaved.size();
    const size_t take = std::min(room, d->pending.size() - d->pending.size() % size_t(channels));
    out->interleaved.insert(out->interleaved.end(), d->pending.begin(), d->pending.begin() + qint64(take));
    if (startSample >= d->pendingStart) {
        d->pending.erase(d->pending.begin(), d->pending.begin() + qint64(take));
        d->pendingStart += qint64(take / size_t(channels));
    }
    out->frames = quint32(out->interleaved.size() / size_t(channels));
    return out->frames > 0;
}

// ---- Lossless trim ---------------------------------------------------------------------------

namespace {
// Output written by us (not FFmpeg's file protocol) so writes go out in 4 MB blocks instead of 32 KB.
struct FileSink {
    QFile file;
    static int write(void *opaque, const uint8_t *buf, int size)
    {
        auto *sink = static_cast<FileSink *>(opaque);
        qint64 done = 0;
        while (done < size) {
            const qint64 n = sink->file.write(reinterpret_cast<const char *>(buf) + done, size - done);
            if (n <= 0)
                return AVERROR(EIO);
            done += n;
        }
        return size;
    }
    static int64_t seek(void *opaque, int64_t offset, int whence)
    {
        auto *sink = static_cast<FileSink *>(opaque);
        if (whence & AVSEEK_SIZE)
            return sink->file.size();
        whence &= ~AVSEEK_FORCE;
        int64_t pos = 0;
        switch (whence) {
        case SEEK_SET: pos = offset; break;
        case SEEK_CUR: pos = sink->file.pos() + offset; break;
        case SEEK_END: pos = sink->file.size() + offset; break;
        default: return AVERROR(EINVAL);
        }
        if (pos < 0 || !sink->file.seek(pos))
            return AVERROR(EIO);
        return pos;
    }
};
constexpr int kSinkBufferSize = 4 * 1024 * 1024;
} // namespace


bool ProResClip::trim(const QString &source, const QString &destination, quint64 startFrame, quint64 frameCount,
                      const std::function<void(double)> &progress, QString *error, QString *note)
{
    QString openError;
    std::shared_ptr<ProResClip> probe = openProRes(source, &openError);
    if (!probe) {
        if (error) *error = openError;
        return false;
    }
    const bool raw = probe->m_codecName.contains(QLatin1String("RAW"), Qt::CaseInsensitive);
    const quint64 total = probe->frameCount();
    probe.reset();

    const MovTrim::Result r = MovTrim::trim(std::filesystem::path(source.toStdWString()),
                                            std::filesystem::path(destination.toStdWString()),
                                            startFrame, frameCount, total, progress);
    const QString message = QString::fromStdString(r.message);
    if (r.status == MovTrim::Status::Ok) {
        if (note) *note = message;
        return true;
    }
    if (r.status == MovTrim::Status::Failed || raw) {
        // ProRes RAW never falls back: FFmpeg's remux would drop the RAW settings.
        if (error) *error = tr("The copy failed.") + QStringLiteral(" (%1)").arg(message);
        return false;
    }
    if (note) *note = QStringLiteral("QuickTime copy not possible (%1); used FFmpeg").arg(message);
    return trimWithFfmpeg(source, destination, startFrame, frameCount, progress, error);
}

bool ProResClip::trimWithFfmpeg(const QString &source, const QString &destination, quint64 startFrame,
                                quint64 frameCount, const std::function<void(double)> &progress, QString *error)
{
    QString openError;
    std::shared_ptr<ProResClip> probe = openProRes(source, &openError);
    if (!probe) {
        if (error) *error = openError;
        return false;
    }
    if (frameCount == 0 || startFrame + frameCount > probe->frameCount()) {
        if (error) *error = tr("The range is outside this clip.");
        return false;
    }

    Input in;
    if (!in.open(source, error))
        return false;
    AVFormatContext *ifmt = in.fmt;
    const int vIndex = av_find_best_stream(ifmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const AVStream *vin = ifmt->streams[vIndex];
    const std::vector<int64_t> &times = probe->d->frameTimestamps;
    const int64_t tIn = times[size_t(startFrame)];
    const int64_t tOut = startFrame + frameCount < times.size()
        ? times[size_t(startFrame + frameCount)]
        : times.back() + av_rescale_q(1, av_inv_q(probe->d->videoRate), vin->time_base);

    FileSink sink;   // declared before the guard so it outlives the output context
    AVFormatContext *ofmt = nullptr;
    int r = avformat_alloc_output_context2(&ofmt, nullptr, "mov", ffPath(destination).constData());
    if (r < 0 || !ofmt) {
        if (error) *error = averror(r);
        return false;
    }
    struct OutGuard {
        AVFormatContext *&f;
        ~OutGuard()
        {
            if (!f)
                return;
            if (f->pb) {
                av_freep(&f->pb->buffer);
                avio_context_free(&f->pb);
            }
            avformat_free_context(f);
        }
    } guard{ofmt};

    // Map video and audio streams; timecode tracks are recreated by the muxer from "timecode" metadata.
    std::vector<int> map(ifmt->nb_streams, -1);
    for (unsigned i = 0; i < ifmt->nb_streams; i++) {
        const AVStream *ist = ifmt->streams[i];
        const bool keep = int(i) == vIndex || ist->codecpar->codec_type == AVMEDIA_TYPE_AUDIO;
        if (!keep)
            continue;
        AVStream *ost = avformat_new_stream(ofmt, nullptr);
        avcodec_parameters_copy(ost->codecpar, ist->codecpar);
        ost->time_base = ist->time_base;
        // The mov muxer needs the frame rate to write the timecode track (without it the track is silently dropped).
        ost->avg_frame_rate = ist->avg_frame_rate;
        ost->r_frame_rate = ist->r_frame_rate;
        ost->disposition = ist->disposition;
        av_dict_copy(&ost->metadata, ist->metadata, 0);
        av_dict_set(&ost->metadata, "timecode", nullptr, 0);
        if (ist->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
            ost->codecpar->codec_tag = 0;   // let the muxer pick the right QuickTime audio tag
        map[i] = ost->index;
    }
    av_dict_copy(&ofmt->metadata, ifmt->metadata, 0);
    for (const char *key : {"major_brand", "minor_version", "compatible_brands", "encoder", "timecode"})
        av_dict_set(&ofmt->metadata, key, nullptr, 0);

    // Timecode: the new file's first frame keeps the source frame's timecode.
    const QString sourceTc = timecodeString(vin, ifmt);
    if (!sourceTc.isEmpty())
        av_dict_set(&ofmt->streams[map[size_t(vIndex)]]->metadata, "timecode",
                    probe->timecodeForFrame(startFrame).toUtf8().constData(), 0);

    sink.file.setFileName(destination);
    if (!sink.file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Unbuffered)) {
        if (error) *error = tr("The copy failed.") + QStringLiteral(" (%1)").arg(sink.file.errorString());
        return false;
    }
    {
        auto *buffer = static_cast<unsigned char *>(av_malloc(kSinkBufferSize));
        ofmt->pb = buffer ? avio_alloc_context(buffer, kSinkBufferSize, 1, &sink, nullptr,
                                               &FileSink::write, &FileSink::seek)
                          : nullptr;
        if (!ofmt->pb)
            av_free(buffer);
        ofmt->flags |= AVFMT_FLAG_CUSTOM_IO;
        r = ofmt->pb ? 0 : AVERROR(ENOMEM);
    }
    AVDictionary *options = nullptr;
    av_dict_set(&options, "movflags", "use_metadata_tags", 0);
    if (r >= 0)
        r = avformat_write_header(ofmt, &options);
    av_dict_free(&options);
    if (r < 0) {
        if (error) *error = tr("The copy failed.") + QStringLiteral(" (%1)").arg(averror(r));
        return false;
    }

    // Read from just before In.
    r = av_seek_frame(ifmt, vIndex, tIn, AVSEEK_FLAG_BACKWARD);
    if (r < 0) {
        if (error) *error = averror(r);
        return false;
    }

    std::vector<bool> done(ifmt->nb_streams, false);
    quint64 written = 0;
    int lastStep = -1;
    AVPacket *pkt = av_packet_alloc();
    bool ok = true;
    while (ok && (r = av_read_frame(ifmt, pkt)) >= 0) {
        const int si = pkt->stream_index;
        const int oi = map[size_t(si)];
        if (oi < 0 || done[size_t(si)] || pkt->pts == AV_NOPTS_VALUE) {
            av_packet_unref(pkt);
            continue;
        }
        const AVStream *ist = ifmt->streams[si];
        AVStream *ost = ofmt->streams[oi];
        bool write = false;

        if (si == vIndex) {
            if (pkt->pts >= tOut) {
                done[size_t(si)] = true;
            } else if (pkt->pts >= tIn) {
                pkt->pts -= tIn;
                pkt->dts = (pkt->dts == AV_NOPTS_VALUE ? pkt->pts : pkt->dts - tIn);
                write = true;
                written++;
            }
        } else {
            const int64_t aIn = av_rescale_q(tIn, vin->time_base, ist->time_base);
            const int64_t aOut = av_rescale_q(tOut, vin->time_base, ist->time_base);
            const int64_t end = pkt->pts + pkt->duration;
            if (pkt->pts >= aOut) {
                done[size_t(si)] = true;
            } else if (end > aIn) {
                const AVCodecParameters *par = ist->codecpar;
                const int bytesPerFrame = av_get_exact_bits_per_sample(par->codec_id) / 8 * par->ch_layout.nb_channels;
                const AVRational sampleBase{1, par->sample_rate};
                if (isPcm(par->codec_id) && bytesPerFrame > 0 && av_cmp_q(ist->time_base, sampleBase) == 0) {
                    // PCM: cut at the exact sample (still lossless: bytes are only dropped, never changed).
                    const int64_t samples = pkt->size / bytesPerFrame;
                    const int64_t cutFront = std::max<int64_t>(0, aIn - pkt->pts);
                    const int64_t cutBack = std::max<int64_t>(0, pkt->pts + samples - aOut);
                    const int64_t keep = samples - cutFront - cutBack;
                    if (keep > 0) {
                        AVPacket *slice = av_packet_alloc();
                        av_new_packet(slice, int(keep * bytesPerFrame));
                        memcpy(slice->data, pkt->data + cutFront * bytesPerFrame, size_t(keep * bytesPerFrame));
                        slice->stream_index = pkt->stream_index;
                        slice->flags = pkt->flags;
                        slice->pts = slice->dts = pkt->pts + cutFront - aIn;
                        slice->duration = keep;
                        av_packet_unref(pkt);
                        av_packet_move_ref(pkt, slice);
                        av_packet_free(&slice);
                        write = true;
                    }
                } else {
                    // Compressed audio can only be cut at packet edges: keep overlapping packets; a negative
                    // start becomes an edit list, so sound stays in sync.
                    pkt->pts -= aIn;
                    pkt->dts = (pkt->dts == AV_NOPTS_VALUE ? pkt->pts : pkt->dts - aIn);
                    write = true;
                }
            }
        }

        if (write) {
            pkt->stream_index = oi;
            pkt->pos = -1;
            av_packet_rescale_ts(pkt, ist->time_base, ost->time_base);
            r = av_interleaved_write_frame(ofmt, pkt);
            if (r < 0) {
                if (error) *error = tr("The copy failed.") + QStringLiteral(" (%1)").arg(averror(r));
                ok = false;
            }
            if (si == vIndex && progress) {
                const int step = int(written * 1000 / frameCount);
                if (step != lastStep) {
                    lastStep = step;
                    progress(double(written) / double(frameCount));
                }
            }
        }
        av_packet_unref(pkt);

        bool allDone = true;
        for (unsigned i = 0; i < ifmt->nb_streams; i++)
            if (map[i] >= 0 && !done[i])
                allDone = false;
        if (allDone)
            break;
    }
    av_packet_free(&pkt);
    if (!ok)
        return false;
    r = av_write_trailer(ofmt);
    if (r >= 0) {
        avio_flush(ofmt->pb);
        r = ofmt->pb->error;
    }
    if (r < 0) {
        if (error) *error = tr("The copy failed.") + QStringLiteral(" (%1)").arg(averror(r));
        return false;
    }
    if (!sink.file.flush()) {
        if (error) *error = tr("The copy failed.") + QStringLiteral(" (%1)").arg(sink.file.errorString());
        return false;
    }
    sink.file.close();
    if (progress)
        progress(1.0);
    if (written != frameCount) {
        if (error) *error = tr("the new file has %1 frames, expected %2").arg(written).arg(frameCount);
        return false;
    }
    return true;
}
