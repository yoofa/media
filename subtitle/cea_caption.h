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

struct CeaService {
  bool digital;
  unsigned number;
  bool operator==(const CeaService&) const = default;
};

// Caption packets may carry more than one 708 service. Keep the assembly
// across access units and report only newly observed services.
class CeaServiceProbe {
 public:
  std::vector<CeaService> Parse(std::span<const uint8_t> triplets);
  void ResetPacket();

 private:
  void Add(CeaService service, std::vector<CeaService>& discovered);
  std::vector<CeaService> known_;
  std::vector<uint8_t> packet_;
  size_t packet_size_ = 0;
};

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
