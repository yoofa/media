#ifndef MEDIA_CODEC_DECODER_REUSE_H_
#define MEDIA_CODEC_DECODER_REUSE_H_

#include <cstdint>
#include <memory>
#include <vector>
#include "media/foundation/media_meta.h"

namespace ave::media {
enum class DecoderReuseResult {
  kCannotReuse,
  kReuseWithFlush,
  kReuseWithReconfiguration,
  kReuseWithoutReconfiguration,
};

struct DecoderReuseEvaluation {
  DecoderReuseResult result = DecoderReuseResult::kCannotReuse;
  // Four-byte length-prefixed AVC parameter sets for switching both ways.
  std::vector<uint8_t> current_parameters;
  std::vector<uint8_t> next_parameters;
};

// Compares format configuration only. The source must separately check DRM
// session compatibility and random access boundaries.
bool SameDecoderConfig(MediaMeta& a, MediaMeta& b);

// Before codec creation, expand the maximum dimensions only if supported.
bool ExtendAdaptiveVideoSize(const std::shared_ptr<MediaMeta>& format,
                             int32_t width,
                             int32_t height);

// A discontinuity with identical configuration requires flushing queued data.
// A continuous switch with new parameters requires an independent key frame.
DecoderReuseEvaluation EvaluateVideoDecoderReuse(
    const std::shared_ptr<MediaMeta>& current,
    const std::shared_ptr<MediaMeta>& next,
    bool discontinuity = false);
}  // namespace ave::media
#endif
