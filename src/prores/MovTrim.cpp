#include "prores/MovTrim.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace MovTrim {
namespace {

struct Unsupported : std::runtime_error { using std::runtime_error::runtime_error; };
struct Failure : std::runtime_error { using std::runtime_error::runtime_error; };

constexpr uint32_t fcc(const char (&s)[5])
{
    return uint32_t(uint8_t(s[0])) << 24 | uint32_t(uint8_t(s[1])) << 16 | uint32_t(uint8_t(s[2])) << 8
        | uint32_t(uint8_t(s[3]));
}

std::string fccName(uint32_t t)
{
    std::string s(4, ' ');
    for (int i = 0; i < 4; i++) {
        const char c = char((t >> (24 - 8 * i)) & 0xff);
        s[size_t(i)] = (c >= 32 && c < 127) ? c : '?';
    }
    return s;
}

// ---- Big-endian helpers --------------------------------------------------------------------------------

uint32_t be32(const uint8_t *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint64_t be64(const uint8_t *p) { return uint64_t(be32(p)) << 32 | be32(p + 4); }
uint16_t be16(const uint8_t *p) { return uint16_t(p[0] << 8 | p[1]); }

void put32(std::vector<uint8_t> &b, uint32_t v)
{
    b.push_back(uint8_t(v >> 24)); b.push_back(uint8_t(v >> 16)); b.push_back(uint8_t(v >> 8)); b.push_back(uint8_t(v));
}
void put64(std::vector<uint8_t> &b, uint64_t v) { put32(b, uint32_t(v >> 32)); put32(b, uint32_t(v)); }
void set32(std::vector<uint8_t> &b, size_t at, uint32_t v)
{
    b[at] = uint8_t(v >> 24); b[at + 1] = uint8_t(v >> 16); b[at + 2] = uint8_t(v >> 8); b[at + 3] = uint8_t(v);
}
void set64(std::vector<uint8_t> &b, size_t at, uint64_t v) { set32(b, at, uint32_t(v >> 32)); set32(b, at + 4, uint32_t(v)); }

struct Reader {
    const std::vector<uint8_t> &b;
    size_t pos = 0;
    const char *what;
    void need(size_t n) const
    {
        if (pos + n > b.size())
            throw Unsupported(std::string("the ") + what + " atom is shorter than expected");
    }
    uint32_t u32() { need(4); const uint32_t v = be32(&b[pos]); pos += 4; return v; }
    uint64_t u64() { need(8); const uint64_t v = be64(&b[pos]); pos += 8; return v; }
    void skip(size_t n) { need(n); pos += n; }
};

// ---- Files -----------------------------------------------------------------------------------------------

class File
{
public:
    File(const std::filesystem::path &path, bool write)
    {
#ifdef _WIN32
        m_f = _wfopen(path.c_str(), write ? L"wb" : L"rb");
#else
        m_f = std::fopen(path.c_str(), write ? "wb" : "rb");
#endif
        if (m_f && write)
            std::setvbuf(m_f, nullptr, _IOFBF, 8 << 20);   // 8 MB writes
    }
    ~File() { if (m_f) std::fclose(m_f); }
    File(const File &) = delete;
    File &operator=(const File &) = delete;

    bool isOpen() const { return m_f != nullptr; }
    void seek(uint64_t pos)
    {
#ifdef _WIN32
        const int r = _fseeki64(m_f, int64_t(pos), SEEK_SET);
#else
        const int r = fseeko(m_f, off_t(pos), SEEK_SET);
#endif
        if (r != 0)
            throw Failure("couldn't seek in the file");
    }
    uint64_t size()
    {
#ifdef _WIN32
        _fseeki64(m_f, 0, SEEK_END);
        const int64_t s = _ftelli64(m_f);
#else
        fseeko(m_f, 0, SEEK_END);
        const int64_t s = int64_t(ftello(m_f));
#endif
        if (s < 0)
            throw Failure("couldn't read the file size");
        return uint64_t(s);
    }
    void read(void *dst, size_t n)
    {
        if (n && std::fread(dst, 1, n, m_f) != n)
            throw Failure("couldn't read the source file");
    }
    void readAt(uint64_t pos, void *dst, size_t n) { seek(pos); read(dst, n); }
    void write(const void *src, size_t n)
    {
        if (n && std::fwrite(src, 1, n, m_f) != n)
            throw Failure("couldn't write the new file (is the disk full?)");
    }
    void close()
    {
        const bool flushed = std::fflush(m_f) == 0;
        const bool closed = std::fclose(m_f) == 0;
        m_f = nullptr;
        if (!flushed || !closed)
            throw Failure("couldn't finish writing the new file (is the disk full?)");
    }

private:
    std::FILE *m_f = nullptr;
};

// ---- Atom tree (the moov only; it's small) -------------------------------------------------------------

struct Atom {
    uint32_t type = 0;
    bool container = false;
    std::vector<uint8_t> data;   // payload, for leaf atoms
    std::vector<Atom> children;  // for containers

    Atom *find(uint32_t t)
    {
        for (Atom &c : children)
            if (c.type == t)
                return &c;
        return nullptr;
    }
};

bool isContainer(uint32_t t)
{
    return t == fcc("moov") || t == fcc("trak") || t == fcc("mdia") || t == fcc("minf") || t == fcc("stbl")
        || t == fcc("edts");
}

void parseChildren(const uint8_t *p, size_t n, std::vector<Atom> &out)
{
    size_t pos = 0;
    while (pos + 8 <= n) {
        uint64_t size = be32(p + pos);
        const uint32_t type = be32(p + pos + 4);
        size_t header = 8;
        if (size == 1) {
            if (pos + 16 > n)
                throw Unsupported("damaged atom");
            size = be64(p + pos + 8);
            header = 16;
        } else if (size == 0) {
            size = n - pos;
        }
        if (size < header || size > n - pos) {
            if (size == 0 && type == 0)
                break;   // QuickTime terminator
            throw Unsupported("damaged '" + fccName(type) + "' atom");
        }
        Atom a;
        a.type = type;
        if (isContainer(type)) {
            a.container = true;
            parseChildren(p + pos + header, size_t(size - header), a.children);
        } else {
            a.data.assign(p + pos + header, p + pos + size);
        }
        out.push_back(std::move(a));
        pos += size_t(size);
    }
}

void serialize(const Atom &a, std::vector<uint8_t> &out)
{
    const size_t start = out.size();
    put32(out, 0);
    put32(out, a.type);
    if (a.container)
        for (const Atom &c : a.children)
            serialize(c, out);
    else
        out.insert(out.end(), a.data.begin(), a.data.end());
    const uint64_t size = out.size() - start;
    if (size > 0xFFFFFFFFull)
        throw Failure("an atom is too large");
    set32(out, start, uint32_t(size));
}

Atom makeLeaf(uint32_t type, std::vector<uint8_t> data)
{
    Atom a;
    a.type = type;
    a.data = std::move(data);
    return a;
}

// Duration fields in mvhd / mdhd / tkhd (version 0: 32-bit, version 1: 64-bit).
size_t durationOffset(uint32_t type, uint8_t version)
{
    if (type == fcc("tkhd"))
        return version == 1 ? 28 : 20;
    return version == 1 ? 24 : 16;   // mvhd, mdhd
}
uint32_t timescaleOf(const Atom &a)   // mvhd, mdhd
{
    if (a.data.size() < 24)
        throw Unsupported("damaged '" + fccName(a.type) + "' atom");
    return be32(&a.data[a.data[0] == 1 ? 20 : 12]);
}
void setDuration(Atom &a, uint64_t duration)
{
    const uint8_t version = a.data.empty() ? 0 : a.data[0];
    const size_t at = durationOffset(a.type, version);
    if (a.data.size() < at + (version == 1 ? 8 : 4))
        throw Unsupported("damaged '" + fccName(a.type) + "' atom");
    if (version == 1)
        set64(a.data, at, duration);
    else if (duration <= 0xFFFFFFFFull)
        set32(a.data, at, uint32_t(duration));
    else
        throw Unsupported("the clip is too long for its '" + fccName(a.type) + "' atom");
}

// ---- Tracks ------------------------------------------------------------------------------------------------

struct SourceChunk {
    uint64_t offset = 0;
    uint64_t firstSample = 0;
    uint32_t count = 0;
    uint32_t sdi = 1;   // sample description index
};

struct Track {
    Atom *trak = nullptr;
    uint32_t handler = 0;
    uint32_t mediaTimescale = 0;

    // Edit list: [empty edit] + one media edit.
    int64_t emptyEdit = 0;      // movie units
    int64_t mediaStart = 0;     // media units
    int64_t segmentMedia = -1;  // media units presented, -1 = to the end

    std::vector<SourceChunk> chunks;
    uint64_t sampleCount = 0;

    // Constant tracks (PCM audio): every sample has the same size and duration. Not expanded per sample.
    bool constant = false;
    uint32_t stszSize = 0;        // value written back to stsz (QuickTime PCM often says 1)
    uint32_t bytesPerSample = 0;  // real bytes per sample
    uint32_t delta = 0;

    // Variable tracks: per-sample tables.
    std::vector<uint64_t> offset;
    std::vector<uint32_t> size;
    std::vector<int64_t> dts;
    std::vector<uint32_t> dur;
    std::vector<int32_t> cts;
    std::vector<uint8_t> sync;
    std::vector<uint32_t> sdi;
    bool hasCtts = false;
    bool hasStss = false;

};

struct Movie {
    uint32_t timescale = 0;
    double presentation(const Track &t, double mediaTime) const
    {
        return double(t.emptyEdit) / timescale + (mediaTime - double(t.mediaStart)) / t.mediaTimescale;
    }
    double media(const Track &t, double seconds) const
    {
        return double(t.mediaStart) + (seconds - double(t.emptyEdit) / timescale) * t.mediaTimescale;
    }
};

Atom &child(Atom &parent, uint32_t type, const char *where)
{
    Atom *a = parent.find(type);
    if (!a)
        throw Unsupported(std::string("a track has no '") + fccName(type) + "' atom in " + where);
    return *a;
}

// Bytes per stsz "sample" for QuickTime sound tracks that use the old sample-size-1 convention.
uint32_t pcmBytesPerFrame(const Atom &stsd)
{
    Reader r{stsd.data, 0, "stsd"};
    r.skip(4);
    const uint32_t count = r.u32();
    if (count != 1)
        throw Unsupported("a sound track has several formats");
    r.skip(8);   // entry size, format
    r.skip(8);   // reserved, data reference index
    r.need(20);
    const size_t base = r.pos;
    const uint16_t version = be16(&stsd.data[base]);
    const uint16_t channels = be16(&stsd.data[base + 8]);
    const uint16_t bits = be16(&stsd.data[base + 10]);
    const int16_t compressionId = int16_t(be16(&stsd.data[base + 12]));
    r.skip(20);
    if (version == 0) {
        if (compressionId != 0 || channels == 0 || bits % 8)
            throw Unsupported("compressed QuickTime sound");
        return uint32_t(channels) * bits / 8;
    }
    if (version == 1) {
        const uint32_t samplesPerPacket = r.u32();
        r.u32();   // bytes per packet
        const uint32_t bytesPerFrame = r.u32();
        if (samplesPerPacket != 1 || bytesPerFrame == 0)
            throw Unsupported("compressed QuickTime sound");
        return bytesPerFrame;
    }
    if (version == 2) {
        r.skip(4 + 8 + 4 + 4 + 4 + 4);   // struct size, rate, channels, 7F000000, bits, flags
        const uint32_t bytesPerPacket = r.u32();
        const uint32_t framesPerPacket = r.u32();
        if (framesPerPacket != 1 || bytesPerPacket == 0)
            throw Unsupported("compressed QuickTime sound");
        return bytesPerPacket;
    }
    throw Unsupported("unknown QuickTime sound description");
}

void loadTrack(Track &t, Movie &movie)
{
    Atom &trak = *t.trak;
    Atom &mdia = child(trak, fcc("mdia"), "trak");
    const Atom &mdhd = child(mdia, fcc("mdhd"), "mdia");
    t.mediaTimescale = timescaleOf(mdhd);
    if (t.mediaTimescale == 0)
        throw Unsupported("a track has no time scale");
    const Atom &hdlr = child(mdia, fcc("hdlr"), "mdia");
    if (hdlr.data.size() < 12)
        throw Unsupported("damaged 'hdlr' atom");
    t.handler = be32(&hdlr.data[8]);
    Atom &minf = child(mdia, fcc("minf"), "mdia");
    Atom &stbl = child(minf, fcc("stbl"), "minf");

    // Self-contained data only (no references to other files).
    if (const Atom *dinf = minf.find(fcc("dinf"))) {   // a leaf here; check its dref flags
        const std::vector<uint8_t> &d = dinf->data;
        // dinf payload: dref atom: size, 'dref', version/flags, count, entries (size, type, version/flags ...)
        if (d.size() >= 16 && be32(&d[4]) == fcc("dref")) {
            const uint32_t count = be32(&d[12]);
            size_t pos = 16;
            for (uint32_t i = 0; i < count; i++) {
                if (pos + 12 > d.size())
                    break;
                const uint32_t entrySize = be32(&d[pos]);
                const uint32_t flags = be32(&d[pos + 8]) & 0xFFFFFF;
                if (!(flags & 1))
                    throw Unsupported("the clip refers to media in other files");
                if (entrySize < 12)
                    break;
                pos += entrySize;
            }
        }
    }

    // Edit list.
    if (Atom *edts = trak.find(fcc("edts"))) {
        if (Atom *elst = edts->find(fcc("elst"))) {
            Reader r{elst->data, 0, "elst"};
            const uint8_t version = elst->data.empty() ? 0 : elst->data[0];
            r.skip(4);
            const uint32_t count = r.u32();
            int media = 0;
            for (uint32_t i = 0; i < count; i++) {
                const int64_t segment = version == 1 ? int64_t(r.u64()) : int64_t(r.u32());
                const int64_t mediaTime = version == 1 ? int64_t(r.u64()) : int64_t(int32_t(r.u32()));
                const uint32_t rate = r.u32();
                if (mediaTime == -1) {
                    if (media)
                        throw Unsupported("the clip has a complex edit list");
                    t.emptyEdit += segment;
                    continue;
                }
                if (++media > 1)
                    throw Unsupported("the clip has a complex edit list");
                if (rate != 0x00010000)
                    throw Unsupported("the clip has a speed change in its edit list");
                t.mediaStart = mediaTime;
                t.segmentMedia = int64_t(std::llround(double(segment) / movie.timescale * t.mediaTimescale));
            }
        }
    }

    // Sample tables.
    const Atom *stsd = stbl.find(fcc("stsd"));
    const Atom *stts = stbl.find(fcc("stts"));
    const Atom *stsc = stbl.find(fcc("stsc"));
    const Atom *stsz = stbl.find(fcc("stsz"));
    const Atom *stco = stbl.find(fcc("stco"));
    const Atom *co64 = stbl.find(fcc("co64"));
    if (stbl.find(fcc("stz2")))
        throw Unsupported("compact sample sizes (stz2)");
    if (!stsd || !stts || !stsc || !stsz || (!stco && !co64))
        throw Unsupported("a track is missing its sample tables");

    std::vector<uint64_t> chunkOffsets;
    {
        const Atom &a = co64 ? *co64 : *stco;
        Reader r{a.data, 0, "stco"};
        r.skip(4);
        const uint32_t n = r.u32();
        r.need(size_t(n) * (co64 ? 8 : 4));
        chunkOffsets.reserve(n);
        for (uint32_t i = 0; i < n; i++)
            chunkOffsets.push_back(co64 ? r.u64() : r.u32());
    }
    struct StscEntry { uint32_t first, perChunk, sdi; };
    std::vector<StscEntry> stscEntries;
    {
        Reader r{stsc->data, 0, "stsc"};
        r.skip(4);
        const uint32_t n = r.u32();
        r.need(size_t(n) * 12);
        for (uint32_t i = 0; i < n; i++) {
            StscEntry e{r.u32(), r.u32(), r.u32()};
            stscEntries.push_back(e);
        }
    }
    uint64_t sample = 0;
    t.chunks.reserve(chunkOffsets.size());
    for (size_t c = 0, e = 0; c < chunkOffsets.size(); c++) {
        while (e + 1 < stscEntries.size() && stscEntries[e + 1].first <= c + 1)
            e++;
        if (stscEntries.empty())
            throw Unsupported("empty sample-to-chunk table");
        SourceChunk ch;
        ch.offset = chunkOffsets[c];
        ch.firstSample = sample;
        ch.count = stscEntries[e].perChunk;
        ch.sdi = stscEntries[e].sdi;
        sample += ch.count;
        t.chunks.push_back(ch);
    }

    Reader sz{stsz->data, 0, "stsz"};
    sz.skip(4);
    const uint32_t constantSize = sz.u32();
    const uint32_t sizeCount = sz.u32();
    if (sizeCount != sample)
        throw Unsupported("the sample tables don't agree (" + std::to_string(sizeCount) + " sizes, "
                          + std::to_string(sample) + " samples in chunks)");
    t.sampleCount = sample;

    struct Run { uint32_t count, delta; };
    std::vector<Run> runs;
    {
        Reader r{stts->data, 0, "stts"};
        r.skip(4);
        const uint32_t n = r.u32();
        r.need(size_t(n) * 8);
        uint64_t total = 0;
        for (uint32_t i = 0; i < n; i++) {
            Run run{r.u32(), r.u32()};
            total += run.count;
            if (run.count)
                runs.push_back(run);
        }
        if (total != sample)
            throw Unsupported("the time table doesn't match the samples");
    }
    const bool hasCtts = stbl.find(fcc("ctts")) != nullptr;

    t.constant = constantSize != 0 && runs.size() == 1 && !hasCtts && t.handler != fcc("vide")
        && t.handler != fcc("tmcd");
    if (t.constant) {
        t.stszSize = constantSize;
        t.delta = runs[0].delta;
        t.bytesPerSample = constantSize;
        if (constantSize == 1 && t.handler == fcc("soun"))
            t.bytesPerSample = pcmBytesPerFrame(*stsd);
        if (t.delta == 0)
            throw Unsupported("a track has zero-length samples");
        return;
    }

    if (sample > 20'000'000)
        throw Unsupported("a track has too many samples");
    const size_t n = size_t(sample);
    t.size.resize(n);
    for (size_t i = 0; i < n; i++)
        t.size[i] = constantSize ? constantSize : sz.u32();
    t.offset.resize(n);
    t.sdi.resize(n);
    for (const SourceChunk &ch : t.chunks) {
        uint64_t off = ch.offset;
        for (uint32_t k = 0; k < ch.count; k++) {
            const size_t i = size_t(ch.firstSample + k);
            t.offset[i] = off;
            t.sdi[i] = ch.sdi;
            off += t.size[i];
        }
    }
    t.dts.resize(n);
    t.dur.resize(n);
    {
        size_t i = 0;
        int64_t time = 0;
        for (const Run &run : runs)
            for (uint32_t k = 0; k < run.count; k++, i++) {
                t.dts[i] = time;
                t.dur[i] = run.delta;
                time += run.delta;
            }
    }
    t.cts.assign(n, 0);
    if (const Atom *ctts = stbl.find(fcc("ctts"))) {
        t.hasCtts = true;
        Reader r{ctts->data, 0, "ctts"};
        r.skip(4);
        const uint32_t entries = r.u32();
        size_t i = 0;
        for (uint32_t e = 0; e < entries; e++) {
            const uint32_t count = r.u32();
            const int32_t value = int32_t(r.u32());
            for (uint32_t k = 0; k < count && i < n; k++)
                t.cts[i++] = value;
        }
    }
    t.sync.assign(n, 1);
    if (const Atom *stss = stbl.find(fcc("stss"))) {
        t.hasStss = true;
        std::fill(t.sync.begin(), t.sync.end(), 0);
        Reader r{stss->data, 0, "stss"};
        r.skip(4);
        const uint32_t entries = r.u32();
        for (uint32_t e = 0; e < entries; e++) {
            const uint32_t s = r.u32();
            if (s >= 1 && s <= n)
                t.sync[s - 1] = 1;
        }
    }
}

// ---- Output ------------------------------------------------------------------------------------------------

struct Range {
    uint64_t offset;
    uint64_t size;
};

struct OutChunk {
    size_t track = 0;
    double start = 0;          // presentation seconds, for interleaving
    std::vector<Range> ranges; // source byte ranges, copied in order
    std::vector<uint8_t> inlineData;
    uint64_t bytes = 0;
    uint32_t samples = 0;
    uint32_t sdi = 1;
    uint64_t outOffset = 0;
};

struct Edit {
    int64_t segment;     // movie units
    int64_t mediaTime;   // media units, -1 = empty
};

struct OutTrack {
    bool keep = false;
    std::vector<size_t> chunkIndices;   // into the global chunk list, in track order
    // sample tables
    std::vector<std::pair<uint32_t, uint32_t>> stts;
    std::vector<int32_t> cts;
    bool writeCtts = false;
    std::vector<uint32_t> stss;
    bool writeStss = false;
    uint32_t constantSize = 0;
    std::vector<uint32_t> sizes;
    uint64_t sampleCount = 0;
    uint64_t mediaDuration = 0;
    std::vector<Edit> edits;
};

void addStts(std::vector<std::pair<uint32_t, uint32_t>> &stts, uint32_t delta, uint64_t count = 1)
{
    while (count) {
        const uint32_t take = uint32_t(std::min<uint64_t>(count, 0xFFFFFFFFu));
        if (!stts.empty() && stts.back().second == delta && stts.back().first <= 0xFFFFFFFFu - take)
            stts.back().first += take;
        else
            stts.push_back({take, delta});
        count -= take;
    }
}

Atom buildElst(const std::vector<Edit> &edits)
{
    bool wide = false;
    for (const Edit &e : edits)
        if (e.segment > 0xFFFFFFFFll || e.mediaTime > 0x7FFFFFFFll)
            wide = true;
    std::vector<uint8_t> d;
    put32(d, wide ? 0x01000000u : 0u);
    put32(d, uint32_t(edits.size()));
    for (const Edit &e : edits) {
        if (wide) {
            put64(d, uint64_t(e.segment));
            put64(d, uint64_t(e.mediaTime));
        } else {
            put32(d, uint32_t(e.segment));
            put32(d, uint32_t(int32_t(e.mediaTime)));
        }
        put32(d, 0x00010000u);
    }
    return makeLeaf(fcc("elst"), std::move(d));
}

// The timecode sample description fields we need.
struct TimecodeFormat {
    uint32_t flags = 0, timescale = 0, frameDuration = 0;
    uint8_t frames = 0;
};
TimecodeFormat readTimecodeFormat(const Atom &stsd, uint32_t sdi)
{
    Reader r{stsd.data, 0, "stsd"};
    r.skip(4);
    const uint32_t count = r.u32();
    for (uint32_t i = 1; i <= count; i++) {
        const size_t start = r.pos;
        const uint32_t size = r.u32();
        const uint32_t format = r.u32();
        if (i == sdi) {
            if (format != fcc("tmcd") || size < 34)
                break;
            r.skip(8 + 4);   // reserved, data ref index, reserved
            TimecodeFormat f;
            f.flags = r.u32();
            f.timescale = r.u32();
            f.frameDuration = r.u32();
            r.need(1);
            f.frames = stsd.data[r.pos];
            return f;
        }
        r.pos = start;
        r.skip(size);
    }
    return {};
}

uint64_t timecodeFramesPerDay(const TimecodeFormat &f)
{
    const uint64_t fps = f.frames;
    if (fps == 0)
        return 0;
    if (f.flags & 0x1) {   // drop frame
        const uint64_t drop = (fps + 7) / 15;   // 2 at 30, 4 at 60
        return 144 * (600 * fps - 9 * drop);
    }
    return 86400 * fps;
}

constexpr double kChunkSeconds = 1.0;
constexpr uint64_t kChunkBytes = 32ull << 20;

} // namespace

// ---- Trim -------------------------------------------------------------------------------------------------

Result trim(const std::filesystem::path &source, const std::filesystem::path &destination,
            uint64_t startFrame, uint64_t frameCount, uint64_t expectedTotalFrames,
            const std::function<void(double)> &progress)
{
    Result result;
    try {
        File in(source, false);
        if (!in.isOpen())
            throw Failure("couldn't open the source file");
        const uint64_t fileSize = in.size();

        // Top-level atoms.
        struct TopAtom { uint32_t type; uint64_t offset, size, header; };
        std::vector<TopAtom> top;
        for (uint64_t pos = 0; pos + 8 <= fileSize;) {
            uint8_t h[16];
            in.readAt(pos, h, 8);
            uint64_t size = be32(h);
            const uint32_t type = be32(h + 4);
            uint64_t header = 8;
            if (size == 1) {
                in.read(h + 8, 8);
                size = be64(h + 8);
                header = 16;
            } else if (size == 0) {
                size = fileSize - pos;
            }
            if (size < header || size > fileSize - pos)
                throw Unsupported("damaged top-level '" + fccName(type) + "' atom");
            top.push_back({type, pos, size, header});
            pos += size;
        }
        const TopAtom *moovTop = nullptr;
        const TopAtom *ftypTop = nullptr;
        for (const TopAtom &a : top) {
            if (a.type == fcc("moov")) {
                if (moovTop)
                    throw Unsupported("more than one 'moov'");
                moovTop = &a;
            } else if (a.type == fcc("ftyp") && !ftypTop) {
                ftypTop = &a;
            } else if (a.type == fcc("moof")) {
                throw Unsupported("fragmented movie files");
            }
        }
        if (!moovTop)
            throw Unsupported("no 'moov' atom");
        if (moovTop->size > (512ull << 20))
            throw Unsupported("the 'moov' atom is unusually large");

        std::vector<uint8_t> moovBytes(size_t(moovTop->size - moovTop->header));
        in.readAt(moovTop->offset + moovTop->header, moovBytes.data(), moovBytes.size());
        Atom moov;
        moov.type = fcc("moov");
        moov.container = true;
        parseChildren(moovBytes.data(), moovBytes.size(), moov.children);
        moovBytes.clear();
        moovBytes.shrink_to_fit();
        if (moov.find(fcc("mvex")))
            throw Unsupported("fragmented movie files");
        Atom *mvhd = moov.find(fcc("mvhd"));
        if (!mvhd)
            throw Unsupported("no 'mvhd' atom");
        Movie movie;
        movie.timescale = timescaleOf(*mvhd);
        if (movie.timescale == 0)
            throw Unsupported("the movie has no time scale");

        std::vector<Track> tracks;
        for (Atom &a : moov.children)
            if (a.type == fcc("trak")) {
                Track t;
                t.trak = &a;
                tracks.push_back(std::move(t));
            }
        for (Track &t : tracks)
            loadTrack(t, movie);

        // The picture track: the video track with the most frames.
        size_t vi = SIZE_MAX;
        for (size_t i = 0; i < tracks.size(); i++)
            if (tracks[i].handler == fcc("vide") && (vi == SIZE_MAX || tracks[i].sampleCount > tracks[vi].sampleCount))
                vi = i;
        if (vi == SIZE_MAX)
            throw Unsupported("no video track");
        const Track &video = tracks[vi];
        for (size_t i = 0; i < video.cts.size(); i++)
            if (video.cts[i] != 0)
                throw Unsupported("the video has reordered frames");

        // Frames shown (edit list applied) must match the app's frame numbers.
        size_t shownFirst = 0, shownEnd = video.dts.size();
        while (shownFirst < shownEnd && video.dts[shownFirst] < video.mediaStart)
            shownFirst++;
        if (video.segmentMedia >= 0) {
            const int64_t endTime = video.mediaStart + video.segmentMedia;
            size_t e = shownFirst;
            while (e < shownEnd && video.dts[e] < endTime)
                e++;
            shownEnd = e;
        }
        const uint64_t shown = shownEnd - shownFirst;
        if (shown != expectedTotalFrames)
            throw Unsupported("the video track has " + std::to_string(shown) + " frames, expected "
                              + std::to_string(expectedTotalFrames));
        if (frameCount == 0 || startFrame + frameCount > shown)
            throw Failure("the range is outside this clip");
        const size_t k0 = shownFirst + size_t(startFrame);
        const size_t k1 = k0 + size_t(frameCount);
        const double pIn = movie.presentation(video, double(video.dts[k0]));
        const double pOut = movie.presentation(video, double(video.dts[k1 - 1]) + video.dur[k1 - 1]);
        const int64_t movieDuration = std::llround((pOut - pIn) * movie.timescale);

        std::vector<OutChunk> chunks;
        std::vector<OutTrack> outs(tracks.size());

        for (size_t ti = 0; ti < tracks.size(); ti++) {
            Track &t = tracks[ti];
            OutTrack &o = outs[ti];
            const double tIn = movie.media(t, pIn);
            const double tOut = movie.media(t, pOut);

            // Timecode: one new sample holding the In point's frame number.
            if (t.handler == fcc("tmcd") && !t.constant && !t.size.empty()) {
                size_t s = 0;
                while (s + 1 < t.dts.size() && double(t.dts[s + 1]) <= tIn)
                    s++;
                if (t.size[s] == 4) {
                    Atom &stbl = *t.trak->find(fcc("mdia"))->find(fcc("minf"))->find(fcc("stbl"));
                    const TimecodeFormat format = readTimecodeFormat(*stbl.find(fcc("stsd")), t.sdi[s]);
                    if (format.timescale && format.frameDuration && format.frames) {
                        uint8_t raw[4];
                        in.readAt(t.offset[s], raw, 4);
                        const uint64_t first = be32(raw);
                        // Count seconds, not frames: timecode is a clock. Phone apps don't space frames
                        // evenly (Blackmagic Camera: 1/500 s steps), so frame N can start most of a frame
                        // away from N timecode frames, and an NLE syncing by timecode places sound by time.
                        // Counting frames put trims ~1 frame late against the source in Resolve (Mac 1.6.2).
                        const double sampleStart = movie.presentation(t, double(t.dts[s]));
                        const double tcFps = double(format.timescale) / format.frameDuration;
                        const int64_t elapsed = std::llround((pIn - sampleStart) * tcFps);
                        uint64_t value = uint64_t(int64_t(first) + elapsed);
                        const uint64_t day = timecodeFramesPerDay(format);
                        if ((format.flags & 0x2) && day)
                            value %= day;
                        OutChunk c;
                        c.track = ti;
                        c.start = pIn;
                        c.inlineData = {uint8_t(value >> 24), uint8_t(value >> 16), uint8_t(value >> 8), uint8_t(value)};
                        c.bytes = 4;
                        c.samples = 1;
                        c.sdi = t.sdi[s];
                        o.chunkIndices.push_back(chunks.size());
                        chunks.push_back(std::move(c));
                        // The sample lasts the whole trim. Blackmagic Camera's timecode track counts in
                        // nanoseconds, so a trim over 4.29 s doesn't fit mdhd/stts's 32 bits (46.8 s wrapped
                        // to 3.88 s, and Resolve rejected the timecode). Re-time the track in movie units.
                        int64_t span = std::max<int64_t>(1, std::llround((pOut - pIn) * t.mediaTimescale));
                        if (span > int64_t(0xFFFFFFFFll)) {
                            Atom &mdhd = *t.trak->find(fcc("mdia"))->find(fcc("mdhd"));
                            if (mdhd.data.size() < 24)
                                throw Unsupported("damaged 'mdhd' atom");
                            set32(mdhd.data, mdhd.data[0] == 1 ? 20 : 12, movie.timescale);
                            span = std::max<int64_t>(1, std::llround((pOut - pIn) * movie.timescale));
                            if (span > int64_t(0xFFFFFFFFll))
                                throw Unsupported("the trim is too long for its timecode track");
                        }
                        const uint32_t d = uint32_t(span);
                        addStts(o.stts, d);
                        o.constantSize = 4;
                        o.sampleCount = 1;
                        o.mediaDuration = d;
                        o.edits.push_back({movieDuration, 0});
                        o.keep = true;
                        continue;
                    }
                }
            }

            if (t.constant) {
                int64_t s0, s1, mediaOffset = 0;
                const double start = std::max(0.0, tIn);
                if (t.delta == 1) {
                    s0 = std::llround(start);
                    s1 = std::llround(tOut);
                } else {
                    s0 = int64_t(std::floor(start / t.delta));
                    s1 = int64_t(std::ceil(tOut / t.delta));
                    mediaOffset = std::llround(start) - s0 * int64_t(t.delta);
                }
                s0 = std::clamp<int64_t>(s0, 0, int64_t(t.sampleCount));
                s1 = std::clamp<int64_t>(s1, 0, int64_t(t.sampleCount));
                if (s1 <= s0)
                    continue;
                const uint64_t maxPerChunk = std::max<uint64_t>(1, uint64_t(kChunkSeconds * t.mediaTimescale / t.delta));
                for (const SourceChunk &ch : t.chunks) {
                    const int64_t a = std::max<int64_t>(s0, int64_t(ch.firstSample));
                    const int64_t b = std::min<int64_t>(s1, int64_t(ch.firstSample + ch.count));
                    for (int64_t p = a; p < b;) {
                        const int64_t q = std::min<int64_t>(b, p + int64_t(maxPerChunk));
                        OutChunk c;
                        c.track = ti;
                        c.start = movie.presentation(t, double(p) * t.delta);
                        c.bytes = uint64_t(q - p) * t.bytesPerSample;
                        c.ranges.push_back({ch.offset + uint64_t(p - int64_t(ch.firstSample)) * t.bytesPerSample, c.bytes});
                        c.samples = uint32_t(q - p);
                        c.sdi = ch.sdi;
                        o.chunkIndices.push_back(chunks.size());
                        chunks.push_back(std::move(c));
                        p = q;
                    }
                }
                o.sampleCount = uint64_t(s1 - s0);
                addStts(o.stts, t.delta, o.sampleCount);
                o.constantSize = t.stszSize;
                o.mediaDuration = o.sampleCount * t.delta;
                int64_t empty = 0;
                if (tIn < 0)
                    empty = std::llround(-tIn / t.mediaTimescale * movie.timescale);
                const int64_t available = std::llround(double(int64_t(o.mediaDuration) - mediaOffset)
                                                       / t.mediaTimescale * movie.timescale);
                if (empty > 0)
                    o.edits.push_back({empty, -1});
                o.edits.push_back({std::max<int64_t>(1, std::min(movieDuration - empty, available)), mediaOffset});
                o.keep = true;
                continue;
            }

            // Variable tracks: video (exact frames) and everything else (samples overlapping the range).
            size_t first = 0, end = 0;
            if (ti == vi) {
                first = k0;
                end = k1;
            } else {
                const size_t n = t.dts.size();
                while (first < n && double(t.dts[first] + std::max<uint32_t>(t.dur[first], 1)) <= tIn)
                    first++;
                end = first;
                while (end < n && double(t.dts[end]) < tOut)
                    end++;
            }
            if (end <= first)
                continue;
            for (size_t i = first; i < end;) {
                OutChunk c;
                c.track = ti;
                c.start = movie.presentation(t, double(t.dts[i]));
                c.sdi = t.sdi[i];
                const int64_t chunkStart = t.dts[i];
                size_t j = i;
                while (j < end && t.sdi[j] == c.sdi && c.bytes + t.size[j] <= kChunkBytes
                       && (j == i || (t.offset[j] == t.offset[j - 1] + t.size[j - 1]
                                      && double(t.dts[j] - chunkStart) < kChunkSeconds * t.mediaTimescale))) {
                    c.bytes += t.size[j];
                    j++;
                }
                if (j == i) {   // a single sample bigger than the chunk limit
                    c.bytes = t.size[i];
                    j = i + 1;
                }
                c.ranges.push_back({t.offset[i], c.bytes});
                c.samples = uint32_t(j - i);
                o.chunkIndices.push_back(chunks.size());
                chunks.push_back(std::move(c));
                i = j;
            }
            o.sampleCount = end - first;
            bool allSync = true;
            for (size_t i = first; i < end; i++) {
                addStts(o.stts, t.dur[i]);
                o.sizes.push_back(t.size[i]);
                o.cts.push_back(t.cts[i]);
                if (t.cts[i] != 0)
                    o.writeCtts = true;
                if (t.sync[i])
                    o.stss.push_back(uint32_t(i - first + 1));
                else
                    allSync = false;
                o.mediaDuration += t.dur[i];
            }
            o.writeStss = t.hasStss && !allSync;
            if (ti == vi) {
                o.edits.push_back({movieDuration, 0});
            } else {
                const double firstTime = double(t.dts[first]);
                int64_t empty = 0, mediaTime = 0;
                if (firstTime > tIn)
                    empty = std::llround((firstTime - tIn) / t.mediaTimescale * movie.timescale);
                else
                    mediaTime = std::llround(tIn - firstTime);
                const int64_t available = std::llround(double(int64_t(o.mediaDuration) - mediaTime)
                                                       / t.mediaTimescale * movie.timescale);
                if (empty > 0)
                    o.edits.push_back({empty, -1});
                const int64_t segment = std::min(movieDuration - empty, available);
                if (segment > 0)
                    o.edits.push_back({segment, mediaTime});
            }
            o.keep = !o.edits.empty();
        }

        // Interleave by time and lay out the new mdat.
        std::vector<size_t> order(chunks.size());
        for (size_t i = 0; i < order.size(); i++)
            order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            if (chunks[a].start != chunks[b].start)
                return chunks[a].start < chunks[b].start;
            return chunks[a].track < chunks[b].track;
        });
        uint64_t payload = 0;
        for (const OutChunk &c : chunks)
            payload += c.bytes;

        std::vector<uint8_t> ftyp;
        if (ftypTop) {
            ftyp.resize(size_t(ftypTop->size));
            in.readAt(ftypTop->offset, ftyp.data(), ftyp.size());
        }
        const bool bigMdat = payload + 8 > 0xFFFFFFFFull;
        const uint64_t mdatHeader = bigMdat ? 16 : 8;
        uint64_t cursor = ftyp.size() + mdatHeader;
        for (size_t idx : order) {
            chunks[idx].outOffset = cursor;
            cursor += chunks[idx].bytes;
        }

        // Rebuild each kept track's tables.
        uint64_t longestTrack = 0;
        for (size_t ti = 0; ti < tracks.size(); ti++) {
            if (!outs[ti].keep)
                continue;
            const OutTrack &o = outs[ti];
            Atom &trak = *tracks[ti].trak;
            Atom &mdia = *trak.find(fcc("mdia"));
            Atom &stbl = *mdia.find(fcc("minf"))->find(fcc("stbl"));

            uint64_t trackDuration = 0;
            for (const Edit &e : o.edits)
                trackDuration += uint64_t(e.segment);
            longestTrack = std::max(longestTrack, trackDuration);
            setDuration(*trak.find(fcc("tkhd")), trackDuration);
            setDuration(*mdia.find(fcc("mdhd")), o.mediaDuration);

            Atom edts;
            edts.type = fcc("edts");
            edts.container = true;
            edts.children.push_back(buildElst(o.edits));
            if (Atom *old = trak.find(fcc("edts"))) {
                *old = std::move(edts);
            } else {
                auto it = std::find_if(trak.children.begin(), trak.children.end(),
                                       [](const Atom &a) { return a.type == fcc("tkhd"); });
                trak.children.insert(it == trak.children.end() ? it : it + 1, std::move(edts));
            }

            std::vector<Atom> table;
            table.push_back(*stbl.find(fcc("stsd")));
            {
                std::vector<uint8_t> d;
                put32(d, 0);
                put32(d, uint32_t(o.stts.size()));
                for (const auto &e : o.stts) {
                    put32(d, e.first);
                    put32(d, e.second);
                }
                table.push_back(makeLeaf(fcc("stts"), std::move(d)));
            }
            if (o.writeCtts) {
                bool negative = false;
                for (int32_t v : o.cts)
                    if (v < 0)
                        negative = true;
                std::vector<uint8_t> d;
                put32(d, negative ? 0x01000000u : 0u);
                const size_t countAt = d.size();
                put32(d, 0);
                uint32_t entries = 0;
                for (size_t i = 0; i < o.cts.size();) {
                    size_t j = i;
                    while (j < o.cts.size() && o.cts[j] == o.cts[i])
                        j++;
                    put32(d, uint32_t(j - i));
                    put32(d, uint32_t(o.cts[i]));
                    entries++;
                    i = j;
                }
                set32(d, countAt, entries);
                table.push_back(makeLeaf(fcc("ctts"), std::move(d)));
            }
            if (o.writeStss) {
                std::vector<uint8_t> d;
                put32(d, 0);
                put32(d, uint32_t(o.stss.size()));
                for (uint32_t s : o.stss)
                    put32(d, s);
                table.push_back(makeLeaf(fcc("stss"), std::move(d)));
            }
            {
                std::vector<uint8_t> d;
                put32(d, 0);
                const size_t countAt = d.size();
                put32(d, 0);
                uint32_t entries = 0, lastPer = 0, lastSdi = 0;
                for (size_t k = 0; k < o.chunkIndices.size(); k++) {
                    const OutChunk &c = chunks[o.chunkIndices[k]];
                    if (k == 0 || c.samples != lastPer || c.sdi != lastSdi) {
                        put32(d, uint32_t(k + 1));
                        put32(d, c.samples);
                        put32(d, c.sdi);
                        entries++;
                        lastPer = c.samples;
                        lastSdi = c.sdi;
                    }
                }
                set32(d, countAt, entries);
                table.push_back(makeLeaf(fcc("stsc"), std::move(d)));
            }
            {
                std::vector<uint8_t> d;
                put32(d, 0);
                put32(d, o.constantSize);
                put32(d, uint32_t(o.sampleCount));
                if (o.constantSize == 0)
                    for (uint32_t s : o.sizes)
                        put32(d, s);
                table.push_back(makeLeaf(fcc("stsz"), std::move(d)));
            }
            {
                uint64_t maxOffset = 0;
                for (size_t idx : o.chunkIndices)
                    maxOffset = std::max(maxOffset, chunks[idx].outOffset);
                const bool wide = maxOffset > 0xFFFFFFFFull;
                std::vector<uint8_t> d;
                put32(d, 0);
                put32(d, uint32_t(o.chunkIndices.size()));
                for (size_t idx : o.chunkIndices) {
                    if (wide)
                        put64(d, chunks[idx].outOffset);
                    else
                        put32(d, uint32_t(chunks[idx].outOffset));
                }
                table.push_back(makeLeaf(wide ? fcc("co64") : fcc("stco"), std::move(d)));
            }
            // Keep any other sample-table atoms that aren't per-sample.
            static const uint32_t rebuilt[] = {fcc("stsd"), fcc("stts"), fcc("ctts"), fcc("stss"), fcc("stsc"),
                                               fcc("stsz"), fcc("stz2"), fcc("stco"), fcc("co64"), fcc("sdtp"),
                                               fcc("stps"), fcc("sgpd"), fcc("sbgp"), fcc("cslg"), fcc("stsh"),
                                               fcc("padb"), fcc("subs"), fcc("saiz"), fcc("saio")};
            for (Atom &a : stbl.children)
                if (std::find(std::begin(rebuilt), std::end(rebuilt), a.type) == std::end(rebuilt))
                    table.push_back(std::move(a));
            stbl.children = std::move(table);
        }
        setDuration(*mvhd, longestTrack);

        // Drop tracks with nothing in the range.
        std::vector<Atom> kept;
        size_t ti = 0, keptTracks = 0;
        for (Atom &a : moov.children) {
            if (a.type == fcc("trak")) {
                if (!outs[ti++].keep)
                    continue;
                keptTracks++;
            }
            kept.push_back(std::move(a));
        }
        moov.children = std::move(kept);
        std::vector<uint8_t> moovOut;
        serialize(moov, moovOut);

        // Write: ftyp, mdat, moov, then any top-level 'uuid' atoms (e.g. XMP).
        File out(destination, true);
        if (!out.isOpen())
            throw Failure("couldn't create the new file");
        out.write(ftyp.data(), ftyp.size());
        {
            std::vector<uint8_t> h;
            if (bigMdat) {
                put32(h, 1);
                put32(h, fcc("mdat"));
                put64(h, payload + 16);
            } else {
                put32(h, uint32_t(payload + 8));
                put32(h, fcc("mdat"));
            }
            out.write(h.data(), h.size());
        }
        std::vector<uint8_t> buffer(8 << 20);
        uint64_t copied = 0;
        int lastStep = -1;
        for (size_t idx : order) {
            const OutChunk &c = chunks[idx];
            if (!c.inlineData.empty()) {
                out.write(c.inlineData.data(), c.inlineData.size());
                copied += c.inlineData.size();
            }
            for (const Range &r : c.ranges) {
                in.seek(r.offset);
                for (uint64_t left = r.size; left;) {
                    const size_t n = size_t(std::min<uint64_t>(left, buffer.size()));
                    in.read(buffer.data(), n);
                    out.write(buffer.data(), n);
                    left -= n;
                    copied += n;
                }
            }
            if (progress && payload) {
                const int step = int(copied * 1000 / payload);
                if (step != lastStep) {
                    lastStep = step;
                    progress(double(copied) / double(payload));
                }
            }
        }
        out.write(moovOut.data(), moovOut.size());
        for (const TopAtom &a : top) {
            if (a.type != fcc("uuid"))
                continue;
            std::vector<uint8_t> raw(size_t(a.size));
            in.readAt(a.offset, raw.data(), raw.size());
            out.write(raw.data(), raw.size());
        }
        out.close();

        result.status = Status::Ok;
        result.message = "QuickTime copy: " + std::to_string(keptTracks) + " tracks, "
            + std::to_string(chunks.size()) + " chunks";
    } catch (const Unsupported &e) {
        result.status = Status::Unsupported;
        result.message = e.what();
    } catch (const Failure &e) {
        result.status = Status::Failed;
        result.message = e.what();
    } catch (const std::bad_alloc &) {
        result.status = Status::Failed;
        result.message = "out of memory";
    }
    if (result.status != Status::Ok) {
        std::error_code ec;
        std::filesystem::remove(destination, ec);
    }
    return result;
}

} // namespace MovTrim
