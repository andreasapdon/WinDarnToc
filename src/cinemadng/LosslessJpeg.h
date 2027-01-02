#pragma once

#include <cstddef>
#include <cstdint>

/// Decodes one tile or strip of lossless JPEG (Huffman, 2 to 16 bits, no subsampling) into `count` samples,
/// in the order they're interleaved in the JPEG, which is how DNG stores sensor data. Returns false if the
/// data isn't that, is damaged, or holds too few samples.
bool decodeLosslessJpeg(const uint8_t *data, size_t length, uint16_t *samples, size_t count);
