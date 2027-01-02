#define _USE_MATH_DEFINES   // for M_PI
#include "JPEG12.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

const uint8_t zigzag[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

struct Huffman {
    static constexpr int fastBits = 10;
    uint16_t fast[1 << fastBits];   // length << 8 | symbol, 0 if the code is longer
    int32_t maxCode[18];            // largest code of each length, -1 if none
    int32_t offset[17];
    uint8_t symbols[256];
    int count = 0;

    bool build(const uint8_t *lengths, const uint8_t *values, int n) {
        memset(fast, 0, sizeof fast);
        memcpy(symbols, values, n);
        count = n;
        int code = 0, k = 0;
        for (int length = 1; length <= 16; length++) {
            offset[length] = k - code;
            for (int i = 0; i < lengths[length - 1]; i++, k++, code++) {
                if (code >= 1 << length) return false;
                if (length <= fastBits) {
                    int shift = fastBits - length;
                    for (int j = 0; j < 1 << shift; j++) fast[(code << shift) + j] = uint16_t(length << 8 | symbols[k]);
                }
            }
            maxCode[length] = lengths[length - 1] ? code - 1 : -1;
            code <<= 1;
        }
        return true;
    }
};

struct Bits {
    const uint8_t *p, *end;
    uint64_t bits = 0;
    int available = 0;
    int invented = 0;   // zero bits supplied past the end of the data

    void fill() {
        while (available <= 56) {
            uint8_t byte = 0;
            if (p < end && (*p != 0xFF || (p + 1 < end && p[1] == 0))) {
                byte = *p;
                p += byte == 0xFF ? 2 : 1;
            } else {
                invented += 8;   // at a marker, or out of data
            }
            bits |= uint64_t(byte) << (56 - available);
            available += 8;
        }
    }
    uint32_t peek(int n) const { return uint32_t(bits >> (64 - n)); }
    void skip(int n) { bits <<= n; available -= n; }
    bool overrun() const { return invented > available; }

    /// -1 if there's no such code.
    int symbol(const Huffman &h) {
        if (available < 32) fill();
        uint16_t quick = h.fast[peek(Huffman::fastBits)];
        if (quick) {
            skip(quick >> 8);
            return quick & 255;
        }
        for (int length = Huffman::fastBits + 1; length <= 16; length++) {
            int32_t code = int32_t(peek(length));
            if (h.maxCode[length] >= 0 && code <= h.maxCode[length]) {
                int i = code + h.offset[length];
                if (i < 0 || i >= h.count) return -1;
                skip(length);
                return h.symbols[i];
            }
        }
        return -1;
    }

    /// An n-bit value, n from 1 to 16, in JPEG's signed form.
    int value(int n) {
        if (available < 32) fill();
        int v = int(peek(n));
        skip(n);
        return v < 1 << (n - 1) ? v - (1 << n) + 1 : v;
    }
};

struct Cosines {
    float c[8][8];   // [frequency][position]
    Cosines() {
        for (int u = 0; u < 8; u++)
            for (int x = 0; x < 8; x++)
                c[u][x] = float((u ? 0.5 : std::sqrt(0.125)) * std::cos((2 * x + 1) * u * M_PI / 16));
    }
};
const Cosines cosines;

/// Plain row-column transform that skips empty rows: most of a block's high frequencies are zero.
void inverseDCT(const float *in, uint32_t rowsUsed, float *out) {
    float rows[64];
    memset(out, 0, 64 * sizeof(float));
    for (int v = 0; v < 8; v++) {
        if (!(rowsUsed >> v & 1)) continue;
        float *row = rows + v * 8;
        for (int x = 0; x < 8; x++) row[x] = in[v * 8] * cosines.c[0][x];
        for (int u = 1; u < 8; u++) {
            float f = in[v * 8 + u];
            if (f == 0) continue;
            for (int x = 0; x < 8; x++) row[x] += f * cosines.c[u][x];
        }
        for (int y = 0; y < 8; y++) {
            float k = cosines.c[v][y];
            for (int x = 0; x < 8; x++) out[y * 8 + x] += k * row[x];
        }
    }
}

/// What the headers say about one component.
struct Component {
    uint8_t id = 0, quant = 0, dc = 0, ac = 0;
    bool done = false;
};

struct Picture {
    int components = 0, width = 0, height = 0, precision = 0, restart = 0;
    Component component[4];
    float quant[4][64] = {};
    bool hasQuant[4] = {}, hasDC[4] = {}, hasAC[4] = {};
};

/// Decodes one scan, holding the components listed in `scan`. Returns where its data ends, or null if it's damaged.
const uint8_t *decodeScan(const Picture &pic, const Huffman *dc, const Huffman *ac, const int *scan, int scanCount,
                          const uint8_t *data, const uint8_t *end, uint16_t *samples, size_t count) {
    const int width = pic.width, height = pic.height, components = pic.components;
    Bits bits{data, end};
    int previous[4] = {};
    int untilRestart = pic.restart;
    const float top = float((1 << pic.precision) - 1), middle = float(1 << (pic.precision - 1)) + 0.5f;
    alignas(16) float block[64], pixels[64];

    for (int by = 0; by < height; by += 8) {
        for (int bx = 0; bx < width; bx += 8) {
            if (pic.restart && untilRestart-- == 0) {
                // Move to the restart marker and begin afresh after it.
                const uint8_t *p = bits.p;
                while (p + 1 < bits.end && !(p[0] == 0xFF && p[1] >= 0xD0 && p[1] <= 0xD7)) p++;
                if (p + 1 >= bits.end) return nullptr;
                bits = Bits{p + 2, bits.end};
                memset(previous, 0, sizeof previous);
                untilRestart = pic.restart - 1;
            }
            for (int index = 0; index < scanCount; index++) {
                const int c = scan[index];
                const Component &component = pic.component[c];
                const float *q = pic.quant[component.quant];
                memset(block, 0, sizeof block);
                int n = bits.symbol(dc[component.dc]);
                if (n < 0 || n > 16) return nullptr;
                // Unsigned, so that damaged data can't overflow.
                if (n) previous[c] = int(unsigned(previous[c]) + unsigned(bits.value(n)));
                block[0] = float(previous[c]) * q[0];
                uint32_t rowsUsed = 1;
                for (int k = 1; k < 64; k++) {
                    int s = bits.symbol(ac[component.ac]);
                    if (s < 0) return nullptr;
                    n = s & 15;
                    if (!n) {
                        if (s != 0xF0) break;   // end of block
                        k += 15;
                        continue;
                    }
                    k += s >> 4;
                    if (k > 63) return nullptr;
                    int at = zigzag[k];
                    block[at] = float(bits.value(n)) * q[at];
                    rowsUsed |= 1u << (at >> 3);
                }
                if (bits.overrun()) return nullptr;
                inverseDCT(block, rowsUsed, pixels);

                int w = std::min(8, width - bx), h = std::min(8, height - by);
                for (int y = 0; y < h; y++) {
                    size_t to = (size_t(by + y) * width + bx) * components + c;
                    for (int x = 0; x < w; x++, to += components) {
                        if (to >= count) break;
                        samples[to] = uint16_t(std::min(std::max(pixels[y * 8 + x] + middle, 0.0f), top));
                    }
                }
            }
        }
    }
    return bits.p;
}

}  // namespace

bool DarnTocDecodeJPEG12(const uint8_t *data, size_t length, uint16_t *samples, size_t count) {
    Picture pic;
    static thread_local Huffman dc[4], ac[4];
    int done = 0;

    if (length < 4 || data[0] != 0xFF || data[1] != 0xD8) return false;
    size_t i = 2;
    while (true) {
        if (i + 4 > length || data[i] != 0xFF) return false;
        uint8_t marker = data[i + 1];
        if (marker == 0xFF) { i++; continue; }   // padding
        size_t size = size_t(data[i + 2]) << 8 | data[i + 3];
        if (size < 2 || i + 2 + size > length) return false;
        const uint8_t *b = data + i + 4, *stop = data + i + 2 + size;
        i += 2 + size;

        if (marker == 0xDB) {
            while (b < stop) {
                int id = *b & 15, wide = *b >> 4;
                b++;
                if (id > 3 || wide > 1 || stop - b < 64 * (wide + 1)) return false;
                for (int k = 0; k < 64; k++, b += wide + 1) pic.quant[id][zigzag[k]] = float(wide ? b[0] << 8 | b[1] : b[0]);
                pic.hasQuant[id] = true;
            }
        } else if (marker == 0xC4) {
            while (b < stop) {
                if (stop - b < 17) return false;
                int id = *b & 15, kind = *b >> 4, n = 0;
                for (int k = 1; k <= 16; k++) n += b[k];
                if (id > 3 || kind > 1 || n > 256 || stop - b < 17 + n) return false;
                if (!(kind ? ac : dc)[id].build(b + 1, b + 17, n)) return false;
                (kind ? pic.hasAC : pic.hasDC)[id] = true;
                b += 17 + n;
            }
        } else if (marker == 0xDD) {
            if (stop - b < 2) return false;
            pic.restart = b[0] << 8 | b[1];
        } else if (marker == 0xC0 || marker == 0xC1) {
            if (stop - b < 6) return false;
            if (pic.components) return false;
            pic.precision = b[0];
            pic.height = b[1] << 8 | b[2];
            pic.width = b[3] << 8 | b[4];
            const int n = b[5];
            if (pic.precision < 8 || pic.precision > 12 || !pic.width || !pic.height || n < 1 || n > 4
                || stop - b < 6 + 3 * n || size_t(pic.width) * n * pic.height < count) return false;
            for (int c = 0; c < n; c++) {
                pic.component[c].id = b[6 + 3 * c];
                pic.component[c].quant = b[8 + 3 * c];
                // One component alone may state any sampling; it means nothing.
                if ((n > 1 && b[7 + 3 * c] != 0x11) || pic.component[c].quant > 3) return false;
            }
            pic.components = n;
        } else if (marker == 0xDA) {
            // The components can share a scan or have one each.
            if (!pic.components || stop - b < 1) return false;
            const int n = b[0];
            int scan[4];
            if (n < 1 || n > pic.components || stop - b < 4 + 2 * n) return false;
            for (int k = 0; k < n; k++) {
                int c = 0;
                while (c < pic.components && pic.component[c].id != b[1 + 2 * k]) c++;
                if (c == pic.components || pic.component[c].done) return false;
                Component &component = pic.component[c];
                component.done = true;
                component.dc = b[2 + 2 * k] >> 4;
                component.ac = b[2 + 2 * k] & 15;
                if (component.dc > 3 || component.ac > 3 || !pic.hasDC[component.dc] || !pic.hasAC[component.ac]
                    || !pic.hasQuant[component.quant]) return false;
                scan[k] = c;
            }
            const uint8_t *next = decodeScan(pic, dc, ac, scan, n, data + i, data + length, samples, count);
            if (!next) return false;
            done += n;
            if (done == pic.components) return true;
            // On to the next marker.
            while (next + 1 < data + length && !(next[0] == 0xFF && next[1] != 0 && next[1] != 0xFF)) next++;
            i = size_t(next - data);
        } else if (marker >= 0xC2 && marker <= 0xCF) {
            return false;   // lossless, progressive or arithmetic
        }
    }
}
