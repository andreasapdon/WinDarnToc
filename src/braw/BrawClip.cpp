// Port of the Mac BRAWBridge (BRAWClip.mm) to the Windows Blackmagic RAW SDK.
// Differences from the Mac SDK: strings are BSTR (not CFString), variants are real OLE VARIANTs,
// booleans are BOOL, and the API header is generated from the SDK's IDL by MIDL at build time.

#include "braw/BrawClip.h"

#include "BlackmagicRawAPIDispatch.h"
#include <oleauto.h>
#include <windows.h>
#include <winver.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QThreadPool>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>

// ---------------------------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------------------------

namespace {

std::mutex gLogLock;
std::function<void(const QString &)> gLogHandler;

void brawLog(const QString &message)
{
    std::function<void(const QString &)> handler;
    {
        std::lock_guard<std::mutex> lock(gLogLock);
        handler = gLogHandler;
    }
    if (handler)
        handler(message);
}

QString tr(const char *text) { return QCoreApplication::translate("BrawClip", text); }

QString hresultError(HRESULT hr, const QString &message)
{
    return QStringLiteral("%1 (HRESULT 0x%2)")
        .arg(message, QString::number(quint32(hr), 16).toUpper().rightJustified(8, QLatin1Char('0')));
}

/// The SDK calls back on its own threads, and we call it from Qt worker threads.
/// Each thread that touches it joins the multithreaded COM apartment (a no-op if already set).
void ensureCom()
{
    thread_local bool initialised = false;
    if (!initialised) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // RPC_E_CHANGED_MODE on Qt's GUI thread: fine
        initialised = true;
    }
}

QString fromBstr(BSTR s)
{
    return s != nullptr ? QString::fromWCharArray(s, int(SysStringLen(s))) : QString();
}

/// An owned BSTR built from a QString.
class Bstr
{
public:
    explicit Bstr(const QString &s)
        : m_b(SysAllocStringLen(reinterpret_cast<const OLECHAR *>(s.utf16()), UINT(s.size()))) {}
    ~Bstr() { SysFreeString(m_b); }
    Bstr(const Bstr &) = delete;
    Bstr &operator=(const Bstr &) = delete;
    operator BSTR() const { return m_b; }

private:
    BSTR m_b;
};

double msSince(const QElapsedTimer &t) { return double(t.nsecsElapsed()) / 1e6; }

IBlackmagicRawFactory *createFactory()
{
    ensureCom();
    // Next to DarnToc.exe first (where the build copies the DLLs), then the SDK folder it was built against.
    IBlackmagicRawFactory *factory = CreateBlackmagicRawFactoryInstance();
    if (factory == nullptr) {
        Bstr dir(QDir::toNativeSeparators(QStringLiteral(BRAW_SDK_LIB_DIR)));
        factory = CreateBlackmagicRawFactoryInstanceFromPath(dir);
    }
    return factory;
}

BlackmagicRawResolutionScale toSdkScale(PreviewScale scale)
{
    switch (scale) {
    case PreviewScale::Full:    return blackmagicRawResolutionScaleFull;
    case PreviewScale::Half:    return blackmagicRawResolutionScaleHalf;
    case PreviewScale::Quarter: return blackmagicRawResolutionScaleQuarter;
    case PreviewScale::Eighth:  return blackmagicRawResolutionScaleEighth;
    }
    return blackmagicRawResolutionScaleQuarter;
}

// VARIANT → QVariant. Arrays longer than 16 and unknown types are summarised as text.
QVariant toQVariant(const VARIANT &v)
{
    switch (v.vt) {
    case VT_UI1:  return QVariant(uint(v.bVal));
    case VT_I2:   return QVariant(int(v.iVal));
    case VT_UI2:  return QVariant(uint(v.uiVal));
    case VT_I4:   return QVariant(int(v.lVal));
    case VT_UI4:  return QVariant(uint(v.ulVal));
    case VT_INT:  return QVariant(int(v.intVal));
    case VT_UINT: return QVariant(uint(v.uintVal));
    case VT_R4:   return QVariant(double(v.fltVal));
    case VT_R8:   return QVariant(v.dblVal);
    case VT_BSTR: return QVariant(fromBstr(v.bstrVal));
    default: break;
    }

    if (v.vt != VT_SAFEARRAY && (v.vt & VT_ARRAY) == 0)
        return {};
    SAFEARRAY *array = (v.vt & VT_BYREF) ? (v.pparray ? *v.pparray : nullptr) : v.parray;
    if (array == nullptr)
        return {};
    VARTYPE type = VT_EMPTY;
    LONG lower = 0, upper = -1;
    if (FAILED(SafeArrayGetVartype(array, &type)) || FAILED(SafeArrayGetLBound(array, 1, &lower))
        || FAILED(SafeArrayGetUBound(array, 1, &upper)))
        return {};
    const long count = upper - lower + 1;
    if (count <= 0)
        return QVariantList();
    if (count > 16)
        return QStringLiteral("(%1 values)").arg(count);

    void *data = nullptr;
    if (FAILED(SafeArrayAccessData(array, &data)) || data == nullptr)
        return {};
    QVariantList out;
    for (long i = 0; i < count; i++) {
        switch (type) {
        case VT_UI1: out << uint(static_cast<quint8 *>(data)[i]); break;
        case VT_I2:  out << int(static_cast<qint16 *>(data)[i]); break;
        case VT_UI2: out << uint(static_cast<quint16 *>(data)[i]); break;
        case VT_I4:  out << int(static_cast<qint32 *>(data)[i]); break;
        case VT_UI4: out << uint(static_cast<quint32 *>(data)[i]); break;
        case VT_R4:  out << double(static_cast<float *>(data)[i]); break;
        case VT_R8:  out << static_cast<double *>(data)[i]; break;
        default: break;
        }
    }
    SafeArrayUnaccessData(array);
    return out;
}

QVariantMap mapFromIterator(IBlackmagicRawMetadataIterator *iterator)
{
    QVariantMap map;
    if (iterator == nullptr)
        return map;
    BSTR key = nullptr;
    while (SUCCEEDED(iterator->GetKey(&key)) && key != nullptr) {
        VARIANT value;
        VariantInit(&value);
        if (SUCCEEDED(iterator->GetData(&value))) {
            const QVariant object = toQVariant(value);
            if (object.isValid())
                map.insert(fromBstr(key), object);
        }
        VariantClear(&value);
        if (iterator->Next() != S_OK)
            break;
    }
    return map;
}

void addFrameAttributes(IBlackmagicRawFrame *frame, QVariantMap &map)
{
    IBlackmagicRawFrameProcessingAttributes *attributes = nullptr;
    if (FAILED(frame->CloneFrameProcessingAttributes(&attributes)) || attributes == nullptr)
        return;
    const struct { BlackmagicRawFrameProcessingAttribute attribute; const char *key; } items[] = {
        { blackmagicRawFrameProcessingAttributeISO,                "processing_iso" },
        { blackmagicRawFrameProcessingAttributeWhiteBalanceKelvin, "processing_white_balance_kelvin" },
        { blackmagicRawFrameProcessingAttributeWhiteBalanceTint,   "processing_white_balance_tint" },
        { blackmagicRawFrameProcessingAttributeExposure,           "processing_exposure" },
    };
    for (const auto &item : items) {
        VARIANT value;
        VariantInit(&value);
        if (SUCCEEDED(attributes->GetFrameAttribute(item.attribute, &value))) {
            const QVariant object = toQVariant(value);
            if (object.isValid())
                map.insert(QString::fromLatin1(item.key), object);
        }
        VariantClear(&value);
    }
    attributes->Release();
}

/// Sets a numeric frame attribute to `change(current)`, kept within the range the SDK allows.
template <typename Change>
bool adjustFrameAttribute(IBlackmagicRawFrameProcessingAttributes *attributes,
                          BlackmagicRawFrameProcessingAttribute attribute, Change change)
{
    const auto number = [](const VARIANT &v, float &out) {
        switch (v.vt) {
        case VT_R4:  out = v.fltVal; return true;
        case VT_UI4: out = float(v.ulVal); return true;
        case VT_I2:  out = float(v.iVal); return true;
        default:     return false;
        }
    };
    VARIANT value, low, high;
    VariantInit(&value);
    VariantInit(&low);
    VariantInit(&high);
    BOOL readOnly = FALSE;
    float current = 0, minimum = 0, maximum = 0;
    bool ok = SUCCEEDED(attributes->GetFrameAttribute(attribute, &value)) && number(value, current)
        && SUCCEEDED(attributes->GetFrameAttributeRange(attribute, &low, &high, &readOnly)) && !readOnly
        && number(low, minimum) && number(high, maximum);
    if (ok) {
        const float wanted = std::min(std::max(float(change(current)), minimum), maximum);
        switch (value.vt) {
        case VT_UI4: value.ulVal = ULONG(std::lround(wanted)); break;
        case VT_I2:  value.iVal = SHORT(std::lround(wanted)); break;
        default:     value.fltVal = wanted; break;
        }
        ok = SUCCEEDED(attributes->SetFrameAttribute(attribute, &value));
    }
    VariantClear(&value);
    VariantClear(&low);
    VariantClear(&high);
    return ok;
}

/// The frame's own processing settings (including any sidecar's) with the preview's exposure and white
/// balance changes made to them. Null if they can't be read. Caller releases.
IBlackmagicRawFrameProcessingAttributes *copyFrameAttributes(IBlackmagicRawFrame *frame, float stops, const WhiteBalance &balance)
{
    IBlackmagicRawFrameProcessingAttributes *attributes = nullptr;
    if (FAILED(frame->CloneFrameProcessingAttributes(&attributes)) || attributes == nullptr)
        return nullptr;

    if (stops != 0 && !adjustFrameAttribute(attributes, blackmagicRawFrameProcessingAttributeExposure,
                                            [&](float v) { return v + stops; }))
        brawLog(QStringLiteral("preview exposure could not be applied to this frame"));
    // A higher colour temperature setting gives a warmer picture.
    if (balance.warmth != 0 && !adjustFrameAttribute(attributes, blackmagicRawFrameProcessingAttributeWhiteBalanceKelvin,
                                                     [&](float v) { return balance.kelvin(std::max(v, 1.0f)); }))
        brawLog(QStringLiteral("preview colour temperature could not be applied to this frame"));
    if (balance.tint != 0 && !adjustFrameAttribute(attributes, blackmagicRawFrameProcessingAttributeWhiteBalanceTint,
                                                   [&](float v) { return v + balance.tint; }))
        brawLog(QStringLiteral("preview tint could not be applied to this frame"));
    return attributes;
}

/// Picks the first allowed value of `attribute` containing one of `preferences` (case-insensitive,
/// in preference order) and sets it. Returns the chosen name, or empty if none was set.
QString setPreferredListValue(IBlackmagicRawClipProcessingAttributes *attributes,
                              BlackmagicRawClipProcessingAttribute attribute, const QStringList &preferences)
{
    unsigned int count = 0;
    BOOL readOnly = FALSE;
    if (FAILED(attributes->GetClipAttributeList(attribute, nullptr, &count, &readOnly)) || count == 0 || readOnly)
        return {};

    std::vector<VARIANT> list(count);
    for (VARIANT &v : list)
        VariantInit(&v);

    QString chosen;
    if (SUCCEEDED(attributes->GetClipAttributeList(attribute, list.data(), &count, &readOnly))) {
        for (const QString &preference : preferences) {
            for (unsigned int i = 0; i < count && chosen.isEmpty(); i++) {
                if (list[i].vt != VT_BSTR || list[i].bstrVal == nullptr)
                    continue;
                const QString name = fromBstr(list[i].bstrVal);
                if (name.contains(preference, Qt::CaseInsensitive))
                    chosen = name;
            }
            if (!chosen.isEmpty())
                break;
        }
    }
    for (VARIANT &v : list)
        VariantClear(&v);
    if (chosen.isEmpty())
        return {};

    VARIANT value;
    VariantInit(&value);
    value.vt = VT_BSTR;
    value.bstrVal = SysAllocStringLen(reinterpret_cast<const OLECHAR *>(chosen.utf16()), UINT(chosen.size()));
    const HRESULT result = attributes->SetClipAttribute(attribute, &value);
    VariantClear(&value);
    return SUCCEEDED(result) ? chosen : QString();
}

QString clipString(IBlackmagicRawClipProcessingAttributes *attributes, BlackmagicRawClipProcessingAttribute attribute)
{
    VARIANT value;
    VariantInit(&value);
    QString string;
    if (SUCCEEDED(attributes->GetClipAttribute(attribute, &value)) && value.vt == VT_BSTR)
        string = fromBstr(value.bstrVal);
    VariantClear(&value);
    return string;
}

bool hasLUTData(IBlackmagicRawClipProcessingAttributes *attributes, BlackmagicRawClipProcessingAttribute sizeAttribute)
{
    VARIANT value;
    VariantInit(&value);
    const bool present = SUCCEEDED(attributes->GetClipAttribute(sizeAttribute, &value)) && value.vt == VT_UI2 && value.uiVal > 1;
    VariantClear(&value);
    return present;
}

// ---------------------------------------------------------------------------------------------
// Per-job request contexts (passed through IBlackmagicRawJob user data)
// ---------------------------------------------------------------------------------------------

enum class ReadKind { Decode, Metadata, FrameAttributes };

/// A synchronous wait for one frame's processing settings. Shared so a timed-out waiter can leave safely.
struct FrameAttributesWait
{
    std::mutex lock;
    std::condition_variable done;
    bool finished = false;
    IBlackmagicRawFrameProcessingAttributes *attributes = nullptr;
    ~FrameAttributesWait() { if (attributes != nullptr) attributes->Release(); }
};

struct DecodeRequest
{
    ReadKind kind = ReadKind::Decode;
    BlackmagicRawResolutionScale scale = blackmagicRawResolutionScaleQuarter;
    std::function<void(QImage, QString)> completion;
    IBlackmagicRawClipProcessingAttributes *clipAttributes = nullptr;   // optional override, owned
    float exposure = 0;                                                 // extra stops for the preview
    WhiteBalance balance;                                               // white balance change for the preview
    std::function<void(QVariantMap, bool)> metadataCompletion;
    std::shared_ptr<FrameAttributesWait> wait;

    ~DecodeRequest() { if (clipAttributes != nullptr) clipAttributes->Release(); }
};

struct TrimRequest
{
    std::function<void(float)> progress;
    std::function<void(QString)> completion;
    // Sidecar settings written into the trimmed file (owned; may be null).
    IBlackmagicRawClipProcessingAttributes *clipAttributes = nullptr;
    IBlackmagicRawFrameProcessingAttributes *frameAttributes = nullptr;

    ~TrimRequest()
    {
        if (clipAttributes != nullptr)  clipAttributes->Release();
        if (frameAttributes != nullptr) frameAttributes->Release();
    }
};

// ---------------------------------------------------------------------------------------------
// SDK callback
// ---------------------------------------------------------------------------------------------

class Callback final : public IBlackmagicRawCallback
{
public:
    std::mutex trimLock;
    IBlackmagicRawJob *activeTrimJob = nullptr;   // owned reference while a trim runs
    bool trimCancelled = false;                   // set by cancelTrim; later trims on this clip are refused

    void STDMETHODCALLTYPE ReadComplete(IBlackmagicRawJob *job, HRESULT result, IBlackmagicRawFrame *frame) override
    {
        ensureCom();
        void *userData = nullptr;
        job->GetUserData(&userData);
        auto *request = static_cast<DecodeRequest *>(userData);
        if (request == nullptr)
            return;

        if (request->kind == ReadKind::Metadata) {
            QVariantMap map;
            if (SUCCEEDED(result)) {
                IBlackmagicRawMetadataIterator *iterator = nullptr;
                if (SUCCEEDED(frame->GetMetadataIterator(&iterator)) && iterator != nullptr) {
                    map = mapFromIterator(iterator);
                    iterator->Release();
                }
                addFrameAttributes(frame, map);
            }
            request->metadataCompletion(map, SUCCEEDED(result));
            delete request;
            return;
        }

        if (request->kind == ReadKind::FrameAttributes) {
            std::shared_ptr<FrameAttributesWait> wait = request->wait;
            {
                std::lock_guard<std::mutex> lock(wait->lock);
                if (SUCCEEDED(result))
                    frame->CloneFrameProcessingAttributes(&wait->attributes);
                wait->finished = true;
            }
            wait->done.notify_all();
            delete request;
            return;
        }

        IBlackmagicRawJob *decodeJob = nullptr;
        IBlackmagicRawFrameProcessingAttributes *frameAttributes = nullptr;   // null: the frame's own settings
        if (SUCCEEDED(result) && (request->exposure != 0 || !request->balance.isNone())) {
            frameAttributes = copyFrameAttributes(frame, request->exposure, request->balance);
            if (frameAttributes == nullptr)
                brawLog(QStringLiteral("preview adjustments could not be applied to this frame"));
        }
        if (SUCCEEDED(result)) result = frame->SetResolutionScale(request->scale);
        if (SUCCEEDED(result)) result = frame->SetResourceFormat(blackmagicRawResourceFormatRGBAU8);
        if (SUCCEEDED(result)) result = frame->CreateJobDecodeAndProcessFrame(request->clipAttributes, frameAttributes, &decodeJob);
        if (SUCCEEDED(result)) result = decodeJob->SetUserData(request);
        if (SUCCEEDED(result)) result = decodeJob->Submit();
        if (decodeJob != nullptr)
            decodeJob->Release();   // the SDK keeps its own reference while the job runs
        if (frameAttributes != nullptr)
            frameAttributes->Release();

        if (FAILED(result)) {
            request->completion(QImage(), hresultError(result, tr("Could not read or decode frame")));
            delete request;
        }
    }

    void STDMETHODCALLTYPE ProcessComplete(IBlackmagicRawJob *job, HRESULT result, IBlackmagicRawProcessedImage *image) override
    {
        void *userData = nullptr;
        job->GetUserData(&userData);
        auto *request = static_cast<DecodeRequest *>(userData);
        if (request == nullptr)
            return;

        unsigned int width = 0, height = 0, sizeBytes = 0;
        void *resource = nullptr;
        BlackmagicRawResourceType type = blackmagicRawResourceTypeBufferCPU;
        if (SUCCEEDED(result)) result = image->GetWidth(&width);
        if (SUCCEEDED(result)) result = image->GetHeight(&height);
        if (SUCCEEDED(result)) result = image->GetResourceSizeBytes(&sizeBytes);
        if (SUCCEEDED(result)) result = image->GetResourceType(&type);
        if (SUCCEEDED(result)) result = image->GetResource(&resource);

        const qsizetype bytesPerRow = qsizetype(width) * 4;
        QImage out;
        QString error;
        if (FAILED(result))
            error = hresultError(result, tr("Frame processing failed"));
        else if (resource == nullptr || qsizetype(sizeBytes) < bytesPerRow * qsizetype(height))
            error = hresultError(E_FAIL, tr("Unexpected processed image buffer"));
        else if (type != blackmagicRawResourceTypeBufferCPU)
            error = hresultError(E_FAIL, tr("Unsupported processed image buffer"));
        else {
            // Copy out: the SDK owns `resource` and reuses it after this callback returns.
            out = QImage(static_cast<const uchar *>(resource), int(width), int(height), bytesPerRow,
                         QImage::Format_RGBX8888).copy();
            if (out.isNull())
                error = hresultError(E_OUTOFMEMORY, tr("Could not create image"));
        }

        request->completion(out, error);
        delete request;
    }

    void STDMETHODCALLTYPE TrimProgress(IBlackmagicRawJob *job, float progress) override
    {
        void *userData = nullptr;
        job->GetUserData(&userData);
        auto *request = static_cast<TrimRequest *>(userData);
        if (request != nullptr && request->progress)
            request->progress(progress);
    }

    void STDMETHODCALLTYPE TrimComplete(IBlackmagicRawJob *job, HRESULT result) override
    {
        void *userData = nullptr;
        job->GetUserData(&userData);
        auto *request = static_cast<TrimRequest *>(userData);
        {
            std::lock_guard<std::mutex> lock(trimLock);
            if (activeTrimJob == job) {
                activeTrimJob->Release();
                activeTrimJob = nullptr;
            }
        }
        if (FAILED(result))
            brawLog(QStringLiteral("trim job finished with %1").arg(hresultError(result, QStringLiteral("error"))));
        if (request != nullptr) {
            request->completion(SUCCEEDED(result) ? QString() : hresultError(result, tr("Trim failed")));
            delete request;
        }
    }

    void STDMETHODCALLTYPE ReadAudioComplete(IBlackmagicRawJob *, HRESULT, IBlackmagicRawAudioBuffer *) override {}
    void STDMETHODCALLTYPE DecodeComplete(IBlackmagicRawJob *, HRESULT) override {}
    void STDMETHODCALLTYPE SidecarMetadataParseWarning(IBlackmagicRawClip *, BSTR fileName, unsigned int line, BSTR info) override
    {
        brawLog(QStringLiteral("sidecar warning in %1 line %2: %3").arg(fromBstr(fileName)).arg(line).arg(fromBstr(info)));
    }
    void STDMETHODCALLTYPE SidecarMetadataParseError(IBlackmagicRawClip *, BSTR fileName, unsigned int line, BSTR info) override
    {
        brawLog(QStringLiteral("sidecar error in %1 line %2: %3").arg(fromBstr(fileName)).arg(line).arg(fromBstr(info)));
    }
    void STDMETHODCALLTYPE PreparePipelineComplete(void *, HRESULT) override {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, LPVOID *ppv) override
    {
        if (ppv == nullptr)
            return E_POINTER;
        if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_IBlackmagicRawCallback)) {
            *ppv = static_cast<IBlackmagicRawCallback *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refCount; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = --m_refCount;
        if (remaining == 0)
            delete this;
        return remaining;
    }

private:
    std::atomic<ULONG> m_refCount{1};
};

} // namespace

// ---------------------------------------------------------------------------------------------
// BrawClip
// ---------------------------------------------------------------------------------------------

struct BrawClip::Impl
{
    IBlackmagicRawFactory *factory = nullptr;
    IBlackmagicRaw *codec = nullptr;
    IBlackmagicRawClip *clip = nullptr;
    Callback *callback = nullptr;
    IBlackmagicRawClipProcessingAttributes *rec709Attributes = nullptr;
    IBlackmagicRawClipProcessingAttributes *noLUTAttributes = nullptr;     // null if the clip's own LUT is off
    IBlackmagicRawClipProcessingAttributes *lutAttributes = nullptr;       // null if the clip's own LUT is on
    IBlackmagicRawClipProcessingAttributes *userLUTAttributes = nullptr;   // can change while open: guarded by userLUTLock
    std::mutex userLUTLock;
    IBlackmagicRawClipAudio *audio = nullptr;
    std::mutex audioLock;
};

void BrawClip::setLogHandler(std::function<void(const QString &)> handler)
{
    std::lock_guard<std::mutex> lock(gLogLock);
    gLogHandler = std::move(handler);
}

QString BrawClip::sdkVersion()
{
    // The Windows SDK's DLL has no version resource and IBlackmagicRawConfiguration::GetVersion
    // reports "0.0", so the version DarnToc was built against is used. If the DLL ever gains a real
    // version number, that wins.
    static const QString version = [] {
        IBlackmagicRawFactory *factory = createFactory();
        if (factory == nullptr)
            return QString();
        QString fromDll;
        if (HMODULE module = GetModuleHandleW(L"BlackmagicRawAPI.dll")) {
            wchar_t path[MAX_PATH + 1] = {};
            if (GetModuleFileNameW(module, path, MAX_PATH) > 0) {
                DWORD ignored = 0;
                const DWORD size = GetFileVersionInfoSizeW(path, &ignored);
                std::vector<char> info(size);
                VS_FIXEDFILEINFO *fixed = nullptr;
                UINT fixedSize = 0;
                if (size > 0 && GetFileVersionInfoW(path, 0, size, info.data())
                    && VerQueryValueW(info.data(), L"\\", reinterpret_cast<LPVOID *>(&fixed), &fixedSize)
                    && fixed != nullptr && (fixed->dwFileVersionMS != 0 || fixed->dwFileVersionLS != 0)) {
                    fromDll = QStringLiteral("%1.%2.%3.%4")
                                  .arg(HIWORD(fixed->dwFileVersionMS)).arg(LOWORD(fixed->dwFileVersionMS))
                                  .arg(HIWORD(fixed->dwFileVersionLS)).arg(LOWORD(fixed->dwFileVersionLS));
                }
            }
        }
        // Logged for diagnostics: which camera models this SDK build knows about.
        IBlackmagicRaw *codec = nullptr;
        if (SUCCEEDED(factory->CreateCodec(&codec))) {
            IBlackmagicRawConfiguration *config = nullptr;
            if (SUCCEEDED(codec->QueryInterface(IID_IBlackmagicRawConfiguration, reinterpret_cast<LPVOID *>(&config)))) {
                BSTR v = nullptr;
                if (SUCCEEDED(config->GetCameraSupportVersion(&v)))
                    brawLog(QStringLiteral("SDK camera support version: %1").arg(fromBstr(v)));
                config->Release();
            }
            codec->Release();
        }
        factory->Release();
        return fromDll.isEmpty() ? QStringLiteral(BRAW_SDK_VERSION) : fromDll;
    }();
    return version;
}

BrawClip::BrawClip() : d(std::make_unique<Impl>()) {}

std::shared_ptr<BrawClip> BrawClip::openBraw(const QString &path, QString *error)
{
    std::shared_ptr<BrawClip> clip(new BrawClip());
    if (!clip->init(path, error))
        return nullptr;
    return clip;
}

bool BrawClip::init(const QString &path, QString *error)
{
    ensureCom();
    m_path = path;
    QElapsedTimer step;
    step.start();

    d->factory = createFactory();
    if (d->factory == nullptr) {
        brawLog(QStringLiteral("framework not found"));
        if (error) *error = tr("Blackmagic RAW framework not found. Is the SDK installed?");
        return false;
    }

    HRESULT result = d->factory->CreateCodec(&d->codec);
    if (FAILED(result)) {
        brawLog(QStringLiteral("CreateCodec failed: %1").arg(hresultError(result, QStringLiteral("error"))));
        if (error) *error = hresultError(result, tr("Could not create codec"));
        return false;
    }
    brawLog(QStringLiteral("factory + codec ready (%1 ms)").arg(msSince(step), 0, 'f', 0));

    d->callback = new Callback();
    step.restart();
    result = d->codec->SetCallback(d->callback);
    if (SUCCEEDED(result)) {
        Bstr nativePath(QDir::toNativeSeparators(path));
        result = d->codec->OpenClip(nativePath, &d->clip);
    }
    if (FAILED(result)) {
        brawLog(QStringLiteral("OpenClip failed after %1 ms: %2").arg(msSince(step), 0, 'f', 0)
                    .arg(hresultError(result, QStringLiteral("error"))));
        if (error) *error = hresultError(result, tr("Could not open %1").arg(QFileInfo(path).fileName()));
        return false;
    }
    brawLog(QStringLiteral("OpenClip (%1 ms)").arg(msSince(step), 0, 'f', 0));

    unsigned long long frames = 0;
    unsigned int w = 0, h = 0;
    d->clip->GetFrameCount(&frames);
    d->clip->GetFrameRate(&m_frameRate);
    d->clip->GetWidth(&w);
    d->clip->GetHeight(&h);
    m_frameCount = frames;
    m_width = w;
    m_height = h;

    BSTR camera = nullptr;
    if (SUCCEEDED(d->clip->GetCameraType(&camera)))
        m_cameraType = fromBstr(camera);
    brawLog(QStringLiteral("clip: %1 frames, %2x%3, %4 fps, camera %5")
                .arg(m_frameCount).arg(m_width).arg(m_height).arg(double(m_frameRate), 0, 'f', 3)
                .arg(m_cameraType.isEmpty() ? QStringLiteral("unknown") : m_cameraType));

    step.restart();
    prepareLUTAttributes();
    brawLog(QStringLiteral("LUT: %1%2").arg(m_lutMode.isEmpty() ? QStringLiteral("unknown") : m_lutMode,
                                            m_hasLUT ? QStringLiteral(" (can be switched for preview: %1)")
                                                             .arg(m_lutTitle.isEmpty() ? QStringLiteral("untitled") : m_lutTitle)
                                                     : QString()));
    readFootageType();
    brawLog(QStringLiteral("footage: %1").arg(m_footageType));
    prepareRec709Attributes();
    brawLog(QStringLiteral("Rec.709 preview: %1 (%2 ms)")
                .arg(m_canPreviewRec709 ? m_rec709Description : QStringLiteral("not available"))
                .arg(msSince(step), 0, 'f', 0));

    step.restart();
    prepareAudio();
    if (m_hasAudio)
        brawLog(QStringLiteral("audio: %1 ch, %2 Hz, %3-bit, %4 samples (%5 ms)").arg(m_audioChannelCount)
                    .arg(m_audioSampleRate).arg(m_audioBitDepth).arg(m_audioSampleCount).arg(msSince(step), 0, 'f', 0));
    else
        brawLog(QStringLiteral("audio: none (%1 ms)").arg(msSince(step), 0, 'f', 0));

    BOOL sidecar = FALSE;
    if (SUCCEEDED(d->clip->GetSidecarFileAttached(&sidecar)))
        m_hasSidecar = sidecar != FALSE;
    if (m_hasSidecar)
        brawLog(QStringLiteral("sidecar attached"));
    return true;
}

BrawClip::~BrawClip()
{
    cancelTrim();

    // FlushJobs blocks until every outstanding job (including an aborted trim the SDK is still winding
    // down) has called back. That can take minutes on a large clip, and the last reference is often
    // dropped on the GUI thread, so tear down on a worker thread instead.
    Impl *impl = d.release();
    QThreadPool::globalInstance()->start([impl] {
        ensureCom();
        if (impl->codec != nullptr)            impl->codec->FlushJobs();
        if (impl->rec709Attributes != nullptr) impl->rec709Attributes->Release();
        if (impl->noLUTAttributes != nullptr)  impl->noLUTAttributes->Release();
        if (impl->lutAttributes != nullptr)    impl->lutAttributes->Release();
        if (impl->userLUTAttributes != nullptr) impl->userLUTAttributes->Release();
        if (impl->audio != nullptr)            impl->audio->Release();
        if (impl->clip != nullptr)             impl->clip->Release();
        if (impl->codec != nullptr)            impl->codec->Release();
        if (impl->factory != nullptr)          impl->factory->Release();
        if (impl->callback != nullptr)         impl->callback->Release();
        delete impl;
    });
}

void BrawClip::waitForOutstandingJobs()
{
    ensureCom();
    if (d->codec != nullptr)
        d->codec->FlushJobs();
}

/// Reads the clip's LUT mode. If its LUT is on, prepares attributes with it switched off; if the clip
/// carries a LUT but has it switched off, prepares attributes with it on.
void BrawClip::prepareLUTAttributes()
{
    IBlackmagicRawClipProcessingAttributes *attributes = nullptr;
    if (FAILED(d->clip->CloneClipProcessingAttributes(&attributes)) || attributes == nullptr)
        return;

    m_lutMode = clipString(attributes, blackmagicRawClipProcessingAttributePost3DLUTMode);
    const bool active = !m_lutMode.isEmpty()
        && !m_lutMode.contains(QLatin1String("Disabled"), Qt::CaseInsensitive)
        && !m_lutMode.contains(QLatin1String("None"), Qt::CaseInsensitive);
    bool usesSidecar = active && m_lutMode.contains(QLatin1String("Sidecar"), Qt::CaseInsensitive);
    QString set;
    if (active) {
        set = setPreferredListValue(attributes, blackmagicRawClipProcessingAttributePost3DLUTMode,
                                    {QStringLiteral("Disabled"), QStringLiteral("None"), QStringLiteral("Off")});
    } else {
        // A LUT made for log would be wrong on a clip already recorded with video contrast.
        const QString gamma = clipString(attributes, blackmagicRawClipProcessingAttributeGamma);
        const bool isLog = !gamma.isEmpty() && !gamma.contains(QLatin1String("Video"), Qt::CaseInsensitive)
            && !gamma.contains(QLatin1String("709"));
        // A sidecar's LUT is the later choice, so it goes first.
        usesSidecar = hasLUTData(attributes, blackmagicRawClipProcessingAttributeSidecarPost3DLUTSize);
        const bool carriesLUT = usesSidecar || hasLUTData(attributes, blackmagicRawClipProcessingAttributeEmbeddedPost3DLUTSize);
        if (isLog && carriesLUT)
            set = setPreferredListValue(attributes, blackmagicRawClipProcessingAttributePost3DLUTMode,
                                        {usesSidecar ? QStringLiteral("Sidecar") : QStringLiteral("Embedded")});
    }
    if (set.isEmpty()) {
        attributes->Release();
        return;
    }
    m_lutTitle = clipString(attributes, usesSidecar ? blackmagicRawClipProcessingAttributeSidecarPost3DLUTTitle
                                                    : blackmagicRawClipProcessingAttributeEmbeddedPost3DLUTTitle);
    if (active)
        d->noLUTAttributes = attributes;
    else
        d->lutAttributes = attributes;
    m_hasLUT = true;
}

void BrawClip::readFootageType()
{
    IBlackmagicRawClipProcessingAttributes *attributes = nullptr;
    if (FAILED(d->clip->CloneClipProcessingAttributes(&attributes)) || attributes == nullptr)
        return;
    const QString gamma = clipString(attributes, blackmagicRawClipProcessingAttributeGamma);
    if (!gamma.isEmpty()) {
        m_footageType = gamma;
        VARIANT gen;
        VariantInit(&gen);
        if (SUCCEEDED(attributes->GetClipAttribute(blackmagicRawClipProcessingAttributeColorScienceGen, &gen)) && gen.vt == VT_UI2)
            m_footageType = QStringLiteral("%1 Gen %2").arg(gamma).arg(gen.uiVal);
        VariantClear(&gen);
    }
    attributes->Release();
}

bool BrawClip::setUserLUT(std::shared_ptr<const LutCube> cube)
{
    if (!cube || cube->size < 2 || cube->size > 256)
        return false;
    ensureCom();

    // The SDK takes a LUT as the clip's sidecar LUT. These attributes are a copy used only for
    // decoding, so nothing is saved: the clip's real sidecar, if any, is left alone.
    IBlackmagicRawClipProcessingAttributes *attributes = nullptr;
    HRESULT result = d->clip->CloneClipProcessingAttributes(&attributes);
    if (FAILED(result) || attributes == nullptr)
        return false;

    const std::vector<float> values = cube->brawValues();
    VARIANT data;
    VariantInit(&data);
    data.parray = SafeArrayCreateVector(VT_R4, 0, ULONG(values.size()));
    if (data.parray != nullptr)
        data.vt = blackmagicRawVariantTypeSafeArray;   // the SDK's own type; it refuses VT_ARRAY | VT_R4
    void *destination = nullptr;
    result = data.parray != nullptr ? SafeArrayAccessData(data.parray, &destination) : E_OUTOFMEMORY;
    if (SUCCEEDED(result)) {
        std::memcpy(destination, values.data(), values.size() * sizeof(float));
        SafeArrayUnaccessData(data.parray);
        const Bstr name(QStringLiteral("DarnToc preview"));
        result = attributes->SetSidecarPost3DLUT(name, name, static_cast<unsigned short>(cube->size), &data);
    }
    if (data.parray != nullptr)
        SafeArrayDestroy(data.parray);   // VariantClear doesn't know the SDK's type; the SDK has its own copy
    if (FAILED(result) || setPreferredListValue(attributes, blackmagicRawClipProcessingAttributePost3DLUTMode,
                                                {QStringLiteral("Sidecar")}).isEmpty()) {
        brawLog(QStringLiteral("Preview LUT of size %1 refused: %2").arg(cube->size)
                    .arg(hresultError(result, QStringLiteral("result"))));
        attributes->Release();
        return false;
    }

    IBlackmagicRawClipProcessingAttributes *old = nullptr;
    {
        std::lock_guard<std::mutex> lock(d->userLUTLock);
        old = d->userLUTAttributes;
        d->userLUTAttributes = attributes;
    }
    if (old != nullptr)
        old->Release();   // a decode still using it holds its own reference
    return true;
}

void BrawClip::prepareRec709Attributes()
{
    IBlackmagicRawClipProcessingAttributes *attributes = nullptr;
    if (FAILED(d->clip->CloneClipProcessingAttributes(&attributes)) || attributes == nullptr)
        return;

    // A LUT on top of a Rec.709 conversion would apply the look twice.
    setPreferredListValue(attributes, blackmagicRawClipProcessingAttributePost3DLUTMode,
                          {QStringLiteral("Disabled"), QStringLiteral("None"), QStringLiteral("Off")});
    const QString gamma = setPreferredListValue(attributes, blackmagicRawClipProcessingAttributeGamma,
        {QStringLiteral("Rec.709"), QStringLiteral("Rec 709"), QStringLiteral("709"), QStringLiteral("Video")});
    const QString gamut = setPreferredListValue(attributes, blackmagicRawClipProcessingAttributeGamut,
        {QStringLiteral("Rec.709"), QStringLiteral("Rec 709"), QStringLiteral("709")});
    if (gamma.isEmpty()) {
        attributes->Release();
        return;
    }
    d->rec709Attributes = attributes;
    m_canPreviewRec709 = true;
    m_rec709Description = gamut.isEmpty() ? gamma : QStringLiteral("%1 / %2").arg(gamma, gamut);
}

void BrawClip::prepareAudio()
{
    IBlackmagicRawClipAudio *audio = nullptr;
    if (FAILED(d->clip->QueryInterface(IID_IBlackmagicRawClipAudio, reinterpret_cast<LPVOID *>(&audio))) || audio == nullptr)
        return;

    BlackmagicRawAudioFormat format = BlackmagicRawAudioFormat(0);
    unsigned int bitDepth = 0, channels = 0, sampleRate = 0;
    unsigned long long sampleCount = 0;
    const bool ok = SUCCEEDED(audio->GetAudioFormat(&format)) && format == blackmagicRawAudioFormatPCMLittleEndian
        && SUCCEEDED(audio->GetAudioBitDepth(&bitDepth)) && (bitDepth == 16 || bitDepth == 24 || bitDepth == 32)
        && SUCCEEDED(audio->GetAudioChannelCount(&channels)) && channels > 0
        && SUCCEEDED(audio->GetAudioSampleRate(&sampleRate)) && sampleRate > 0
        && SUCCEEDED(audio->GetAudioSampleCount(&sampleCount)) && sampleCount > 0;
    if (!ok) {
        audio->Release();
        return;
    }
    d->audio = audio;
    m_hasAudio = true;
    m_audioBitDepth = bitDepth;
    m_audioChannelCount = channels;
    m_audioSampleRate = sampleRate;
    m_audioSampleCount = sampleCount;
}

bool BrawClip::readAudio(qint64 startSample, quint32 maxFrames, AudioChunk *out)
{
    if (d->audio == nullptr || out == nullptr || startSample < 0 || quint64(startSample) >= m_audioSampleCount || maxFrames == 0)
        return false;
    ensureCom();

    const quint64 remaining = m_audioSampleCount - quint64(startSample);
    const quint32 frames = quint32(qMin<quint64>(maxFrames, remaining));
    const quint32 channels = m_audioChannelCount;
    // Allocate for 4-byte containers; the real sample size is derived from bytesRead below.
    std::vector<quint8> raw(size_t(frames) * channels * 4);

    unsigned int samplesRead = 0, bytesRead = 0;
    HRESULT result;
    {
        std::lock_guard<std::mutex> lock(d->audioLock);
        result = d->audio->GetAudioSamples(startSample, raw.data(), unsigned(raw.size()), frames, &samplesRead, &bytesRead);
    }
    if (FAILED(result) || samplesRead == 0)
        return false;

    quint32 bytesPerSample = m_audioBitDepth / 8;
    if (bytesRead > 0)
        bytesPerSample = bytesRead / (samplesRead * channels);
    if (bytesPerSample < 2 || bytesPerSample > 4)
        return false;

    out->channels = channels;
    out->frames = samplesRead;
    out->interleaved.resize(size_t(samplesRead) * channels);
    const bool is24In32 = (m_audioBitDepth == 24 && bytesPerSample == 4);   // assume low-aligned
    const quint8 *src = raw.data();
    for (size_t i = 0; i < out->interleaved.size(); i++) {
        float v = 0;
        switch (bytesPerSample) {
        case 2: { qint16 x; std::memcpy(&x, src, 2); v = x / 32768.0f; break; }
        case 3: { const qint32 x = qint32(quint32(src[0]) << 8 | quint32(src[1]) << 16 | quint32(src[2]) << 24); v = x / 2147483648.0f; break; }
        case 4: { qint32 x; std::memcpy(&x, src, 4); if (is24In32) x = qint32(quint32(x) << 8); v = x / 2147483648.0f; break; }
        }
        out->interleaved[i] = v;
        src += bytesPerSample;
    }
    return true;
}

QVariantMap BrawClip::clipMetadata() const
{
    IBlackmagicRawMetadataIterator *iterator = nullptr;
    if (FAILED(d->clip->GetMetadataIterator(&iterator)) || iterator == nullptr)
        return {};
    const QVariantMap map = mapFromIterator(iterator);
    iterator->Release();
    return map;
}

void BrawClip::readFrameMetadata(quint64 frameIndex, std::function<void(QVariantMap, bool)> completion)
{
    if (frameIndex >= m_frameCount) {
        completion({}, false);
        return;
    }
    ensureCom();
    auto *request = new DecodeRequest();
    request->kind = ReadKind::Metadata;
    request->metadataCompletion = completion;

    IBlackmagicRawJob *job = nullptr;
    HRESULT result = d->clip->CreateJobReadFrame(frameIndex, &job);
    if (SUCCEEDED(result)) result = job->SetUserData(request);
    if (SUCCEEDED(result)) result = job->Submit();
    if (job != nullptr) job->Release();
    if (FAILED(result)) {
        delete request;
        completion({}, false);
    }
}

/// Synchronously reads one frame's processing settings (ISO, WB, tint, exposure, including sidecar
/// overrides). Not on the GUI thread. Returns an owned IBlackmagicRawFrameProcessingAttributes* or null.
void *BrawClip::copyFrameAttributesAtFrame(quint64 frameIndex)
{
    auto wait = std::make_shared<FrameAttributesWait>();
    auto *request = new DecodeRequest();
    request->kind = ReadKind::FrameAttributes;
    request->wait = wait;

    IBlackmagicRawJob *job = nullptr;
    HRESULT result = d->clip->CreateJobReadFrame(frameIndex, &job);
    if (SUCCEEDED(result)) result = job->SetUserData(request);
    if (SUCCEEDED(result)) result = job->Submit();
    if (job != nullptr) job->Release();
    if (FAILED(result)) {
        delete request;
        return nullptr;
    }

    std::unique_lock<std::mutex> lock(wait->lock);
    if (!wait->done.wait_for(lock, std::chrono::seconds(30), [&] { return wait->finished; })) {
        brawLog(QStringLiteral("reading frame %1's processing settings timed out after 30 s").arg(frameIndex));
        return nullptr;   // the callback still owns the request; `wait` keeps itself alive
    }
    IBlackmagicRawFrameProcessingAttributes *attributes = wait->attributes;
    wait->attributes = nullptr;
    return attributes;
}

QString BrawClip::timecodeForFrame(quint64 frameIndex) const
{
    BSTR tc = nullptr;
    if (FAILED(d->clip->GetTimecodeForFrame(frameIndex, &tc)))
        return {};
    return fromBstr(tc);
}

void BrawClip::decodeFrame(quint64 frameIndex, PreviewScale scale, std::function<void(QImage, QString)> completion)
{
    if (frameIndex >= m_frameCount) {
        completion(QImage(), hresultError(E_INVALIDARG, tr("Frame index out of range")));
        return;
    }
    ensureCom();

    IBlackmagicRawClipProcessingAttributes *attributes = nullptr;
    switch (previewLook()) {
    case PreviewLook::Rec709: attributes = d->rec709Attributes; break;
    case PreviewLook::NoLUT:  attributes = d->noLUTAttributes;  break;
    case PreviewLook::LUT:    attributes = d->lutAttributes;    break;
    case PreviewLook::UserLUT:
    case PreviewLook::AsShot: break;
    }
    if (previewLook() == PreviewLook::UserLUT) {
        std::lock_guard<std::mutex> lock(d->userLUTLock);
        attributes = d->userLUTAttributes;
        if (attributes != nullptr)
            attributes->AddRef();
    } else if (attributes != nullptr) {
        attributes->AddRef();
    }

    auto *request = new DecodeRequest();
    request->scale = toSdkScale(scale);
    request->completion = completion;
    request->clipAttributes = attributes;
    request->exposure = previewExposure();
    request->balance = previewWhiteBalance();

    IBlackmagicRawJob *readJob = nullptr;
    HRESULT result = d->clip->CreateJobReadFrame(frameIndex, &readJob);
    if (SUCCEEDED(result)) result = readJob->SetUserData(request);
    if (SUCCEEDED(result)) result = readJob->Submit();
    if (readJob != nullptr) readJob->Release();
    if (FAILED(result)) {
        delete request;
        completion(QImage(), hresultError(result, tr("Could not start frame read")));
    }
}

bool BrawClip::trim(const QString &destination, quint64 startFrame, quint64 frameCount,
                    std::function<void(float)> progress, std::function<void(QString)> completion, QString *error)
{
    if (frameCount == 0 || startFrame >= m_frameCount || startFrame + frameCount > m_frameCount) {
        if (error) *error = hresultError(E_INVALIDARG, tr("Trim range is outside the clip"));
        return false;
    }
    ensureCom();

    auto *request = new TrimRequest();
    request->progress = progress;
    request->completion = completion;

    // If a sidecar is attached, write its settings (clip-level: gamma, LUT, highlight recovery…;
    // frame-level from the first frame: ISO, WB, tint, exposure) into the trimmed file.
    if (m_hasSidecar) {
        d->clip->CloneClipProcessingAttributes(&request->clipAttributes);
        request->frameAttributes = static_cast<IBlackmagicRawFrameProcessingAttributes *>(copyFrameAttributesAtFrame(startFrame));
    }

    IBlackmagicRawJob *job = nullptr;
    Bstr destinationPath(QDir::toNativeSeparators(destination));
    HRESULT result = d->clip->CreateJobTrim(destinationPath, startFrame, frameCount,
                                            request->clipAttributes, request->frameAttributes, &job);
    if (SUCCEEDED(result))
        result = job->SetUserData(request);
    if (SUCCEEDED(result)) {
        std::lock_guard<std::mutex> lock(d->callback->trimLock);
        if (d->callback->trimCancelled)
            result = E_ABORT;                   // Cancel arrived before the trim started
        else if (d->callback->activeTrimJob != nullptr)
            result = E_FAIL;                    // one trim at a time
        else
            d->callback->activeTrimJob = job;   // our reference; released in TrimComplete
    }
    if (FAILED(result)) {
        if (job != nullptr)
            job->Release();
        delete request;
        if (error) *error = hresultError(result, result == E_ABORT ? tr("Trim cancelled")
                                                                   : tr("Could not start trim (or one is already running)"));
        return false;
    }

    // Submit outside the lock: callbacks take the same lock.
    result = job->Submit();
    if (FAILED(result)) {
        {
            std::lock_guard<std::mutex> lock(d->callback->trimLock);
            if (d->callback->activeTrimJob == job)
                d->callback->activeTrimJob = nullptr;
        }
        job->Release();
        delete request;
        if (error) *error = hresultError(result, tr("Could not submit trim"));
        return false;
    }
    return true;
}

void BrawClip::cancelTrim()
{
    if (!d || d->callback == nullptr)
        return;
    IBlackmagicRawJob *job = nullptr;
    {
        std::lock_guard<std::mutex> lock(d->callback->trimLock);
        d->callback->trimCancelled = true;
        job = d->callback->activeTrimJob;
        if (job != nullptr)
            job->AddRef();
    }
    // Abort outside the lock: TrimComplete may fire synchronously and takes the same lock.
    if (job != nullptr) {
        brawLog(QStringLiteral("aborting trim job"));
        job->Abort();
        job->Release();
    }
}
