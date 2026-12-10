#ifndef MEDIA_SUBTITLE_CEA_CAPTION_H_
#define MEDIA_SUBTITLE_CEA_CAPTION_H_

#include <span>

#include "media/codec/codec_id.h"
#include "subtitle.h"

namespace ave::media {

// A zero NAL length size denotes Annex B framing.
std::vector<uint8_t> ExtractCeaCaptions(std::span<const uint8_t> access_unit,
                                        CodecId codec,
                                        size_t nal_length_size = 0);

class CeaCaption {
 public:
  CeaCaption(bool digital, int service);
  ~CeaCaption();

  bool AddPacket(int64_t pts, std::span<const uint8_t> triplets);
  void Reset();
  SubtitleSnapshot At(int64_t pts);

 private:
  class Decoder;
  bool digital_;
  int service_;
  std::unique_ptr<Decoder> decoder_;
  SubtitleTimeline timeline_;
};

}  // namespace ave::media
#endif
