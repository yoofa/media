#ifndef MEDIA_SUBTITLE_XSUB_H_
#define MEDIA_SUBTITLE_XSUB_H_

#include <span>
#include <utility>

#include "subtitle.h"

namespace ave::media {

std::optional<std::pair<int64_t, int64_t>> XsubTimes(
    std::span<const uint8_t> header);
bool AddXsub(SubtitleTimeline& timeline,
             std::span<const uint8_t> packet,
             bool alpha,
             int canvas_width,
             int canvas_height);

}  // namespace ave::media
#endif
