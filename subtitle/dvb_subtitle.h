#ifndef MEDIA_SUBTITLE_DVB_SUBTITLE_H_
#define MEDIA_SUBTITLE_DVB_SUBTITLE_H_

#include <span>

#include "subtitle.h"

namespace ave::media {

class DvbSubtitle {
 public:
  explicit DvbSubtitle(std::span<const uint8_t> descriptor);
  ~DvbSubtitle();
  bool AddPacket(int64_t pts, std::span<const uint8_t> payload);
  SubtitleSnapshot At(int64_t pts) const;

 private:
  class Decoder;
  std::unique_ptr<Decoder> decoder_;
  struct Display {
    int64_t end;
    size_t bytes;
    SubtitleCues cues;
  };
  std::map<int64_t, Display> displays_;
  size_t bytes_ = 0;
};

class TeletextSubtitle {
 public:
  explicit TeletextSubtitle(unsigned page);
  bool AddPacket(int64_t pts, std::span<const uint8_t> payload);
  SubtitleSnapshot At(int64_t pts) const;

 private:
  unsigned page_;
  bool receiving_ = false;
  std::map<unsigned, std::string> rows_;
  std::string visible_;
  SubtitleTimeline timeline_;
};

}  // namespace ave::media
#endif
