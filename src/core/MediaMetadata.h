#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace pf {

constexpr int kMaxImportedAudioChannels = 8;
constexpr int kMaxImportedAudioSampleRate = 192000;
constexpr std::size_t kMaxDecodedAudioBytes =
    static_cast<std::size_t>(512) * 1024u * 1024u;
constexpr double kMaxImportedAudioMegabytes = 100.0;

inline int importedAudioChannels(int channels) {
    return std::clamp(channels > 0 ? channels : 2, 1, kMaxImportedAudioChannels);
}

inline std::size_t estimatedDecodedAudioBytes(double duration, int sampleRate, int channels) {
    if (!std::isfinite(duration) || duration <= 0.0 || sampleRate <= 0 ||
        channels <= 0) {
        return 0;
    }
    const long double bytes = static_cast<long double>(duration) *
                              static_cast<long double>(sampleRate) *
                              static_cast<long double>(channels) * sizeof(float);
    if (bytes >= static_cast<long double>(std::numeric_limits<std::size_t>::max())) {
        return std::numeric_limits<std::size_t>::max();
    }
    return static_cast<std::size_t>(std::ceil(bytes));
}

inline bool decodedAudioExceedsBudget(double duration, int sampleRate, int channels,
                                      std::size_t limit = kMaxDecodedAudioBytes) {
    return estimatedDecodedAudioBytes(duration, sampleRate, channels) > limit;
}

}  // namespace pf
