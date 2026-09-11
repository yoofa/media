#ifndef AVE_MEDIA_AUDIO_AUDIO_TIMESTAMP_TRACKER_H_
#define AVE_MEDIA_AUDIO_AUDIO_TIMESTAMP_TRACKER_H_

#include <cstdint>
#include <limits>
#include <mutex>

#include "base/errors.h"
#include "media/audio/audio.h"

namespace ave::media {

// Validates whole observations without changing the position/time pairing.
// All sources of one track share this state, including fallback observations.
class AudioTimestampTracker {
 public:
  void Reset() {
    std::scoped_lock lock(mutex_);
    last_ = {};
  }

  status_t Observe(AudioTimestamp observation,
                   AudioTimestamp* output,
                   bool wraps_at_32_bits = false) {
    if (!output) {
      return BAD_VALUE;
    }
    std::scoped_lock lock(mutex_);
    if (observation.framePosition < 0 || observation.timeNs <= 0 ||
        observation.quality == AudioTimestampQuality::UNKNOWN) {
      return INVALID_OPERATION;
    }
    if (wraps_at_32_bits) {
      constexpr int64_t kRange = int64_t{1} << 32;
      constexpr int64_t kHalfRange = kRange / 2;
      int64_t position = (last_.framePosition & ~(kRange - 1)) |
                         (observation.framePosition & (kRange - 1));
      // A small decrease is jitter or a stale observation, not a wrap.
      if (position < last_.framePosition - kHalfRange) {
        if (position > std::numeric_limits<int64_t>::max() - kRange) {
          return INVALID_OPERATION;
        }
        position += kRange;
      } else if (position - last_.framePosition > kHalfRange &&
                 last_.quality != AudioTimestampQuality::UNKNOWN) {
        return INVALID_OPERATION;
      }
      observation.framePosition = position;
    }
    if (observation.framePosition < last_.framePosition ||
        observation.timeNs < last_.timeNs) {
      return INVALID_OPERATION;
    }
    last_ = observation;
    *output = observation;
    return OK;
  }

 private:
  std::mutex mutex_;
  AudioTimestamp last_;
};

}  // namespace ave::media

#endif  // AVE_MEDIA_AUDIO_AUDIO_TIMESTAMP_TRACKER_H_
