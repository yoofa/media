#ifndef AVE_MEDIA_AUDIO_PLAYBACK_POSITION_UNWRAPPER_H_
#define AVE_MEDIA_AUDIO_PLAYBACK_POSITION_UNWRAPPER_H_

#include <cstdint>
#include <mutex>

namespace ave::media {

// Extends a wrapping 32-bit platform counter in its original unit.
class PlaybackPositionUnwrapper {
 public:
  void Reset() {
    std::scoped_lock lock(mutex_);
    latest_ = -1;
  }

  int64_t Extend(uint32_t position) {
    std::scoped_lock lock(mutex_);
    constexpr int64_t kRange = int64_t{1} << 32;
    int64_t extended = position;
    if (latest_ >= 0) {
      extended += latest_ & ~(kRange - 1);
      if (latest_ - extended > kRange / 2) {
        extended += kRange;
      } else if (extended - latest_ > kRange / 2 && extended >= kRange) {
        extended -= kRange;
      }
    }
    if (extended > latest_) {
      latest_ = extended;
    }
    return extended;
  }

 private:
  std::mutex mutex_;
  int64_t latest_ = -1;
};

}  // namespace ave::media

#endif  // AVE_MEDIA_AUDIO_PLAYBACK_POSITION_UNWRAPPER_H_
