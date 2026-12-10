#ifndef MEDIA_SUBTITLE_CEA_CAPTION_H_
#define MEDIA_SUBTITLE_CEA_CAPTION_H_

#include <span>

#include "subtitle.h"

namespace ave::media {

// Returns the valid A/53 cc_data triplets from an Annex B access unit.
std::vector<uint8_t> ExtractH264Captions(std::span<const uint8_t> access_unit);

class CeaCaption {
 public:
  CeaCaption(bool digital, int service);
  ~CeaCaption();

  bool AddPacket(int64_t pts, std::span<const uint8_t> triplets);
  void Reset();
  SubtitleSnapshot At(int64_t pts) const;

 private:
  class Decoder;
  bool digital_;
  int service_;
  std::unique_ptr<Decoder> decoder_;
  SubtitleTimeline timeline_;
};

}  // namespace ave::media
#endif
