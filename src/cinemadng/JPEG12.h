// Decodes the lossy 12-bit JPEG that Blackmagic cameras and some converters put in CinemaDNG.
// The same file as the Mac's BRAWBridge/JPEG12.cpp, apart from M_PI for MSVC.

#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Decodes one tile or strip: `length` bytes of sequential Huffman JPEG (8 to 12 bits, no subsampling)
/// into `count` samples. They're written in the order they're interleaved in the JPEG, which is how DNG
/// stores sensor data. Returns false if the data isn't that, is damaged, or holds too few samples.
bool DarnTocDecodeJPEG12(const uint8_t *data, size_t length, uint16_t *samples, size_t count);

#ifdef __cplusplus
}
#endif
