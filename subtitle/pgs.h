#ifndef MEDIA_SUBTITLE_PGS_H_
#define MEDIA_SUBTITLE_PGS_H_
#include "subtitle.h"

namespace ave::media {
// Indexes display sets in the compressed SUP stream; random access replays
// from the last epoch boundary without retaining decoded bitmaps.
class PgsSource {
 public:
  static std::shared_ptr<PgsSource> Open(std::string bytes);
  int DisplayAt(int64_t time) const;
  std::optional<int64_t> Next(int display) const;
  std::optional<SubtitleCues> Decode(int display) const;

 private:
  struct Display {
    int64_t time;
    size_t epoch, end;
  };
  std::string bytes_;
  std::vector<Display> displays_;
};
}  // namespace ave::media
#endif
