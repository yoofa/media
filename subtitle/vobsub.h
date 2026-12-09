#ifndef MEDIA_SUBTITLE_VOBSUB_H_
#define MEDIA_SUBTITLE_VOBSUB_H_

#include <array>
#include <span>

#include "subtitle.h"

namespace ave::media {

// Stores compressed DVD subpicture units and decodes the current picture.
class VobSub {
 public:
  static std::shared_ptr<VobSub> Open(std::string_view index);
  static std::shared_ptr<VobSub> OpenPair(std::string_view index,
                                          std::span<const uint8_t> sectors);
  bool AddPacket(std::span<const uint8_t> packet,
                 int64_t pts_us,
                 int64_t duration_us);
  SubtitleSnapshot At(int64_t time_us);

 private:
  struct Picture {
    int64_t end_us;
    int x, y, width, height;
    std::array<size_t, 2> fields;
    std::array<std::array<uint8_t, 4>, 4> colors;
    std::vector<uint8_t> rle;
  };

  SubtitleCues Decode(const Picture& picture) const;

  int width_ = 0;
  int height_ = 0;
  std::array<uint32_t, 16> palette_{};
  std::map<int64_t, Picture> pictures_;
  size_t bytes_ = 0;
  std::optional<int64_t> cached_;
  SubtitleCues cues_;
};

}  // namespace ave::media

#endif  // MEDIA_SUBTITLE_VOBSUB_H_
