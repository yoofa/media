#include "decoder_reuse.h"
#include <algorithm>
#include <cstring>
#include <utility>
#include "base/buffer.h"
#if defined(AVE_ANDROID)
#include "android/android_media_codec_list.h"
#endif

namespace ave::media {
bool SameDecoderConfig(MediaMeta& a, MediaMeta& b) {
  if (a.mime() != b.mime() || a.stream_type() != b.stream_type()) {
    return false;
  }
  if (a.stream_type() == MediaType::VIDEO &&
      (a.width() != b.width() || a.height() != b.height())) {
    return false;
  }
  const auto left = a.private_data();
  const auto right = b.private_data();
  if (!left || !right) {
    return left == right;
  }
  return left->size() == right->size() &&
         (left->empty() ||
          std::memcmp(left->data(), right->data(), left->size()) == 0);
}

namespace {
// Keep the same four-byte NAL lengths as the media samples. Android
// converts the complete access unit to Annex B at the codec boundary.
std::vector<uint8_t> AvcParameterSets(MediaMeta& format) {
  const auto config = format.private_data();
  if (format.codec() != CodecId::AVE_CODEC_ID_H264 || !config ||
      config->size() < 7 || config->size() > 65536) {
    return {};
  }
  const auto* data = config->data();
  if (data[0] != 1 || (data[4] & 3) != 3) {
    return {};
  }
  std::vector<uint8_t> result;
  size_t offset = 5;
  for (int type : {7, 8}) {
    if (offset >= config->size()) {
      return {};
    }
    const int count = data[offset++] & (type == 7 ? 31 : 255);
    if (!count) {
      return {};
    }
    for (int i = 0; i < count; ++i) {
      if (config->size() - offset < 2) {
        return {};
      }
      const auto length =
          static_cast<size_t>(data[offset]) * 256 + data[offset + 1];
      offset += 2;
      if (!length || length > config->size() - offset ||
          (data[offset] & 31) != type) {
        return {};
      }
      result.insert(result.end(), {0, 0, data[offset - 2], data[offset - 1]});
      result.insert(result.end(), data + offset, data + offset + length);
      offset += length;
    }
  }
  return result;
}
#if defined(AVE_ANDROID)
// Before a session exists, conservatively probe secure playback for Widevine.
// The codec factory repeats the query with the actual MediaCrypto and tunnel.
bool RequiresSecureProbe(MediaMeta& format) {
  const auto drm = format.drm_init_data();
  return drm && std::ranges::any_of(drm->schemes, [](const auto& scheme) {
           return scheme.uuid == kWidevineUuid;
         });
}
#endif
}  // namespace
bool ExtendAdaptiveVideoSize(const std::shared_ptr<MediaMeta>& format,
                             int32_t width,
                             int32_t height) {
  if (!format || format->stream_type() != MediaType::VIDEO ||
      !format->track_info() || width <= 0 || height <= 0 ||
      format->width() <= 0 || format->height() <= 0) {
    return false;
  }
#if defined(AVE_ANDROID)
  if (AvcParameterSets(*format).empty()) {
    return false;
  }
  auto& video = format->track_info()->video();
  if (width == format->width() && height == format->height()) {
    return true;
  }
  if (width <= video.adaptive_width && height <= video.adaptive_height) {
    return true;
  }
  auto old_width = video.adaptive_width;
  auto old_height = video.adaptive_height;
  video.adaptive_width = std::max({old_width, format->width(), width});
  video.adaptive_height = std::max({old_height, format->height(), height});
  const auto& list = AndroidMediaCodecList::GetInstance();
  if (!list.FindMatchingCodecs({.info = {.requires_secure_playback =
                                             RequiresSecureProbe(*format)},
                                .format = format})
           .empty()) {
    return true;
  }
  video.adaptive_width = old_width;
  video.adaptive_height = old_height;
#endif
  return false;
}

DecoderReuseEvaluation EvaluateVideoDecoderReuse(
    const std::shared_ptr<MediaMeta>& current,
    const std::shared_ptr<MediaMeta>& next,
    bool discontinuity) {
  if (!current || !next || current->stream_type() != MediaType::VIDEO ||
      next->stream_type() != MediaType::VIDEO || !current->track_info() ||
      !next->track_info() || current->codec() != next->codec() ||
      current->mime() != next->mime() || current->width() <= 0 ||
      current->height() <= 0 || next->width() <= 0 || next->height() <= 0 ||
      static_cast<bool>(current->drm_init_data()) !=
          static_cast<bool>(next->drm_init_data())) {
    return {};
  }
  auto& original = *current;
  if (SameDecoderConfig(original, *next)) {
    return {.result = discontinuity
                          ? DecoderReuseResult::kReuseWithFlush
                          : DecoderReuseResult::kReuseWithoutReconfiguration};
  }
  const auto& video = original.track_info()->video();
  const bool encrypted = original.drm_init_data() != nullptr;
  const bool configured = video.adaptive_width > 0 && video.adaptive_height > 0;
  if (discontinuity || (encrypted && !configured) ||
      next->width() > (configured ? video.adaptive_width : original.width()) ||
      next->height() >
          (configured ? video.adaptive_height : original.height())) {
    return {};
  }
  auto from = AvcParameterSets(original);
  auto to = AvcParameterSets(*next);
  if (from.empty() || to.empty()) {
    return {};
  }
#if defined(AVE_ANDROID)
  // An alternative may only be supported by a software decoder. Check
  // the preferred decoder for the primary format before changing sizes.
  const auto& list = AndroidMediaCodecList::GetInstance();
  const bool secure = RequiresSecureProbe(original);
  const auto primary = list.FindMatchingCodecs(
      {.info = {.requires_secure_playback = secure}, .format = current});
  // Even a downswitch within the initial dimensions needs adaptive playback.
  // Probe on a copy because the candidate is shared with the source.
  auto probe = std::make_shared<MediaMeta>(*next);
  auto& bounds = probe->track_info()->video();
  bounds.adaptive_width = next->width();
  bounds.adaptive_height = next->height();
  const auto matches = list.FindMatchingCodecs(
      {.info = {.requires_secure_playback = secure}, .format = probe});
  if (primary.empty() ||
      std::ranges::find(matches, primary.front()) == matches.end()) {
    return {};
  }
#endif

  return {.result = DecoderReuseResult::kReuseWithReconfiguration,
          .current_parameters = std::move(from),
          .next_parameters = std::move(to)};
}
}  // namespace ave::media
