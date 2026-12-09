#ifndef MEDIA_SUBTITLE_ASS_SUBTITLE_H_
#define MEDIA_SUBTITLE_ASS_SUBTITLE_H_

#include <span>

#include "media/foundation/media_utils.h"
#include "subtitle.h"

namespace ave::media {

// A libass track and renderer. Construct on the load worker or player
// sequence, then use from the player sequence exclusively.
class AssSubtitle {
 public:
  static std::shared_ptr<AssSubtitle> Open(std::string script);
  static std::shared_ptr<AssSubtitle> OpenEmbedded(
      std::span<const uint8_t> header,
      std::span<const SubtitleFont> fonts);

  ~AssSubtitle();

  bool AddPacket(std::string_view packet,
                 int64_t start_us,
                 int64_t duration_us);
  SubtitleSnapshot At(int64_t time_us, int width, int height);

 private:
  struct State;
  explicit AssSubtitle(std::unique_ptr<State> state);

  std::unique_ptr<State> state_;
};

}  // namespace ave::media

#endif  // MEDIA_SUBTITLE_ASS_SUBTITLE_H_
