#pragma once

// Lossless trim of a QuickTime (.mov) file by editing its atoms directly, the way a QuickTime editor
// does: the camera's sample descriptions (ProRes / ProRes RAW settings, colour, audio format, timecode
// format) and metadata are copied byte for byte, the sample tables are rebuilt for the chosen range,
// and only the frames and audio samples in that range are copied. Nothing is decoded or re-encoded.
//
// Plain C++17, no Qt or FFmpeg, so it can be tested on its own.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace MovTrim {

enum class Status {
    Ok,
    Unsupported,   // a file layout this trimmer doesn't handle (the caller may use another method)
    Failed,        // reading or writing failed
};

struct Result {
    Status status = Status::Failed;
    std::string message;   // why it failed, or a one-line summary on success (for the log)
};

/// Copies video frames [startFrame, startFrame + frameCount) and the matching audio, timecode and other
/// tracks to `destination`. `expectedTotalFrames` is the clip's frame count as the app sees it; the trim
/// refuses to run if the file's own video track disagrees, so frame numbers always mean the same thing.
Result trim(const std::filesystem::path &source, const std::filesystem::path &destination,
            uint64_t startFrame, uint64_t frameCount, uint64_t expectedTotalFrames,
            const std::function<void(double)> &progress);

} // namespace MovTrim
