#include "cinemadng/LosslessJpeg.h"

#include <cstring>
#include <vector>

namespace {

struct Table
{
    bool present = false;
    int32_t maxCode[17];   // largest code of each length, -1 if none
    int32_t offset[17];
    uint8_t symbols[256];
    int count = 0;
    uint16_t fast[512];    // length << 8 | symbol, 0 if the code is longer than 9 bits

    bool build(const uint8_t *lengths, const uint8_t *values, int n)
    {
        std::memset(fast, 0, sizeof fast);
        std::memcpy(symbols, values, size_t(n));
        count = n;
        int code = 0, k = 0;
        for (int length = 1; length <= 16; length++) {
            offset[length] = k - code;
            for (int i = 0; i < lengths[length - 1]; i++, k++, code++) {
                if (code >= 1 << length)
                    return false;
                if (length <= 9)
                    for (int j = 0; j < 1 << (9 - length); j++)
                        fast[(code << (9 - length)) + j] = uint16_t(length << 8 | symbols[k]);
            }
            maxCode[length] = lengths[length - 1] ? code - 1 : -1;
            code <<= 1;
        }
        present = true;
        return true;
    }
};

struct Bits
{
    const uint8_t *p, *end;
    uint64_t bits = 0;
    int available = 0;
    int invented = 0;   // zero bits supplied past the end of the data

    void fill()
    {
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

    /// The next difference, or false if the data is damaged.
    bool difference(const Table &t, int *out)
    {
        if (available < 32)
            fill();
        int size = -1;
        if (const uint16_t quick = t.fast[peek(9)]) {
            skip(quick >> 8);
            size = quick & 255;
        } else {
            for (int length = 10; length <= 16; length++) {
                const int32_t code = int32_t(peek(length));
                if (t.maxCode[length] >= 0 && code <= t.maxCode[length]) {
                    const int i = code + t.offset[length];
                    if (i < 0 || i >= t.count)
                        return false;
                    skip(length);
                    size = t.symbols[i];
                    break;
                }
            }
        }
        if (size < 0 || size > 16)
            return false;
        if (size == 0) {
            *out = 0;
        } else if (size == 16) {
            *out = 32768;   // has no bits of its own
        } else {
            const int v = int(peek(size));
            skip(size);
            *out = v < 1 << (size - 1) ? v - (1 << size) + 1 : v;
        }
        return invented <= available;
    }
};

} // namespace

bool decodeLosslessJpeg(const uint8_t *data, size_t length, uint16_t *samples, size_t count)
{
    if (length < 4 || data[0] != 0xFF || data[1] != 0xD8)
        return false;
    std::vector<Table> tables(4);
    int components = 0, width = 0, height = 0, precision = 0, restart = 0;
    uint8_t ids[4] = {};

    size_t i = 2;
    while (true) {
        if (i + 4 > length || data[i] != 0xFF)
            return false;
        const uint8_t marker = data[i + 1];
        if (marker == 0xFF) { i++; continue; }   // padding
        const size_t size = size_t(data[i + 2]) << 8 | data[i + 3];
        if (size < 2 || i + 2 + size > length)
            return false;
        const uint8_t *b = data + i + 4, *stop = data + i + 2 + size;
        i += 2 + size;

        if (marker == 0xC4) {
            while (b < stop) {
                if (stop - b < 17)
                    return false;
                const int id = *b & 15;
                int n = 0;
                for (int k = 1; k <= 16; k++) n += b[k];
                if (id > 3 || *b >> 4 || n > 256 || stop - b < 17 + n || !tables[size_t(id)].build(b + 1, b + 17, n))
                    return false;
                b += 17 + n;
            }
        } else if (marker == 0xDD) {
            if (stop - b < 2)
                return false;
            restart = b[0] << 8 | b[1];
        } else if (marker == 0xC3) {
            if (stop - b < 6 || components)
                return false;
            precision = b[0];
            height = b[1] << 8 | b[2];
            width = b[3] << 8 | b[4];
            components = b[5];
            if (precision < 2 || precision > 16 || !width || !height || components < 1 || components > 4
                || stop - b < 6 + 3 * components || size_t(width) * size_t(height) * size_t(components) < count)
                return false;
            for (int c = 0; c < components; c++) {
                ids[c] = b[6 + 3 * c];
                if (components > 1 && b[7 + 3 * c] != 0x11)
                    return false;
            }
        } else if (marker == 0xDA) {
            // DNG has all the components in one scan.
            if (!components || stop - b < 4 + 2 * components || b[0] != components)
                return false;
            const Table *table[4];
            for (int c = 0; c < components; c++) {
                const int id = b[2 + 2 * c] >> 4;
                if (b[1 + 2 * c] != ids[c] || id > 3 || !tables[size_t(id)].present)
                    return false;
                table[c] = &tables[size_t(id)];
            }
            const int predictor = b[1 + 2 * components], shift = b[3 + 2 * components] & 15;
            if (predictor < 1 || predictor > 7 || shift >= precision)
                return false;

            Bits bits{data + i, data + length};
            const size_t row = size_t(width) * size_t(components);
            std::vector<uint16_t> above(row), line(row);
            const int first = 1 << (precision - shift - 1);
            int untilRestart = restart;
            bool fresh = true;   // at the start, and after each restart
            size_t written = 0;
            for (int y = 0; y < height && written < count; y++) {
                for (int x = 0; x < width; x++) {
                    if (restart && untilRestart-- == 0) {
                        const uint8_t *p = bits.p;
                        while (p + 1 < bits.end && !(p[0] == 0xFF && p[1] >= 0xD0 && p[1] <= 0xD7)) p++;
                        if (x != 0 || p + 1 >= bits.end)   // only ever at the start of a line
                            return false;
                        bits = Bits{p + 2, bits.end};
                        untilRestart = restart - 1;
                        fresh = true;
                    }
                    for (int c = 0; c < components; c++) {
                        const size_t at = size_t(x) * size_t(components) + size_t(c);
                        int guess;
                        if (fresh) {
                            guess = x ? line[at - size_t(components)] : first;
                        } else if (x == 0) {
                            guess = above[at];
                        } else {
                            const int a = line[at - size_t(components)], up = above[at], corner = above[at - size_t(components)];
                            switch (predictor) {
                            case 1: guess = a; break;
                            case 2: guess = up; break;
                            case 3: guess = corner; break;
                            case 4: guess = a + up - corner; break;
                            case 5: guess = a + ((up - corner) >> 1); break;
                            case 6: guess = up + ((a - corner) >> 1); break;
                            default: guess = (a + up) >> 1; break;
                            }
                        }
                        int difference;
                        if (!bits.difference(*table[c], &difference))
                            return false;
                        line[at] = uint16_t(guess + difference);
                    }
                }
                for (size_t k = 0; k < row && written < count; k++)
                    samples[written++] = uint16_t(line[k] << shift);
                above.swap(line);
                fresh = false;
            }
            return written == count;
        } else if (marker >= 0xC0 && marker <= 0xCF) {
            return false;   // not lossless Huffman
        }
    }
}
