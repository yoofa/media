#ifndef MEDIA_SUBTITLE_PGS_H_
#define MEDIA_SUBTITLE_PGS_H_

#include <mutex>
#include <span>

#include "subtitle.h"

namespace ave::media {

// Retains compressed display sets. Decoding replays from the nearest epoch.
class PgsSource {
 public:
  static std::shared_ptr<PgsSource> Open(std::string bytes);
  // Accepts complete display sets or whole segments split across packets.
  // Returns true when a new display set is published.
  bool AddPacket(int64_t pts_us, std::span<const uint8_t> packet);
  int64_t DisplayAt(int64_t time) const;
  std::optional<int64_t> Next(int64_t display) const;
  std::optional<SubtitleCues> Decode(int64_t display) const;

 private:
  struct Display {
    bool epoch;
    std::shared_ptr<const std::vector<uint8_t>> packet;
  };

  mutable std::mutex mutex_;
  std::map<int64_t, Display> displays_;
  size_t bytes_ = 0;
  int64_t pending_pts_ = -1;
  bool pending_epoch_ = false;
  std::vector<uint8_t> pending_;
};

}  // namespace ave::media
#endif
