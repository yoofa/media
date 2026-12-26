/*
 * media_utils.h
 * Copyright (C) 2023 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef MEDIA_UTILS_H
#define MEDIA_UTILS_H

#include <sys/types.h>

#include <memory>
#include <optional>
#include <variant>
#include <vector>

#include "base/buffer.h"
#include "base/units/time_delta.h"
#include "base/units/timestamp.h"

#include "../audio/channel_layout.h"
#include "../codec/codec_id.h"
#include "color_space.h"
#include "drm_info.h"
#include "pixel_format.h"

namespace ave {
namespace media {

enum class MediaType {
  UNKNOWN = -1,  ///< Usually treated as MEDIA_TYPE_DATA
  VIDEO,
  AUDIO,
  DATA,  ///< Opaque data information usually continuous
  TIMED_TEXT,
  SUBTITLE,
  ATTACHMENT,  ///< Opaque data information usually sparse
  NB,
  MAX,
};

// Returns nullptr if the type has no media name.
const char* get_media_type_string(MediaType media_type);
const char* get_media_type_log_tag(MediaType media_type);

enum class PictureType {
  NONE = -1,
  I,
  P,
  B,
  S,
  SI,
  SP,
  BI,
  D,
};

enum class FieldOrder {
  kUNSPECIFIED = -1,
  kPROGRESSIVE,  ///< Progressive scan
  kTOP_FIELD_FIRST,
  kBOTTOM_FIELD_FIRST,
};

// max csd data size 4k
static constexpr size_t kMaxCsdSize =
    4096;  // or whatever maximum size is appropriate

/*******************************************************/
struct AudioSampleInfo {
  // The compressed payload includes an ADTS header.
  bool has_adts_header = false;

  CodecId codec_id = CodecId::AVE_CODEC_ID_NONE;
  int64_t sample_rate_hz = -1;
  ChannelLayout channel_layout = CHANNEL_LAYOUT_NONE;
  int64_t samples_per_channel = -1;
  int16_t bits_per_sample = -1;

  base::Timestamp pts = base::Timestamp::MinusInfinity();
  base::Timestamp dts = base::Timestamp::MinusInfinity();
  base::TimeDelta duration = base::TimeDelta::MinusInfinity();

  bool eos = false;

  std::shared_ptr<base::Buffer> private_data;
};

struct VideoSampleInfo {
  CodecId codec_id = CodecId::AVE_CODEC_ID_NONE;
  int32_t stride = -1;
  int32_t width = -1;
  int32_t height = -1;
  int16_t rotation = -1;

  // timestamp
  base::Timestamp pts = base::Timestamp::MinusInfinity();
  base::Timestamp dts = base::Timestamp::MinusInfinity();
  base::TimeDelta duration = base::TimeDelta::MinusInfinity();

  bool eos = false;

  // raw
  PixelFormat pixel_format = PixelFormat::AVE_PIX_FMT_NONE;
  ColorSpace color_space;
  FieldOrder field_order = FieldOrder::kUNSPECIFIED;

  std::pair<int32_t, int32_t> sample_aspect_ratio = {1, 1};

  // encoded
  PictureType picture_type = PictureType::NONE;
  int16_t qp = -1;

  std::shared_ptr<base::Buffer> private_data;
};

struct OtherSampleInfo {
  CodecId codec_id = CodecId::AVE_CODEC_ID_NONE;
  base::Timestamp pts = base::Timestamp::MinusInfinity();
  base::Timestamp dts = base::Timestamp::MinusInfinity();
  base::TimeDelta duration = base::TimeDelta::MinusInfinity();
  // Present for subtitle documents with their own cue timestamps.
  // Converts document time to the player's media timeline.
  std::optional<int64_t> subtitle_time_offset_us;
};

struct MediaSampleInfo {
  std::shared_ptr<const CryptoInfo> crypto;
  // Retain this segment's initialization data across asynchronous prefetch.
  std::shared_ptr<const DrmInitData> drm;
  explicit MediaSampleInfo(MediaType type) : sample_type(type) {
    if (sample_type == MediaType::AUDIO) {
      sample_info = AudioSampleInfo();
    } else if (sample_type == MediaType::VIDEO) {
      sample_info = VideoSampleInfo();
    } else {
      sample_info = OtherSampleInfo();
    }
  }
  MediaSampleInfo() : MediaSampleInfo(MediaType::UNKNOWN) {}

  AudioSampleInfo& audio() { return std::get<AudioSampleInfo>(sample_info); }
  VideoSampleInfo& video() { return std::get<VideoSampleInfo>(sample_info); }

  const AudioSampleInfo& audio() const {
    return std::get<AudioSampleInfo>(sample_info);
  }
  const VideoSampleInfo& video() const {
    return std::get<VideoSampleInfo>(sample_info);
  }

  OtherSampleInfo& other() { return std::get<OtherSampleInfo>(sample_info); }
  const OtherSampleInfo& other() const {
    return std::get<OtherSampleInfo>(sample_info);
  }

  MediaType sample_type = MediaType::UNKNOWN;
  std::variant<OtherSampleInfo, AudioSampleInfo, VideoSampleInfo> sample_info;
};

/*******************************************************/
struct AudioTrackInfo {
  int32_t channel_count = 0;
  int64_t sample_rate_hz = -1;
  ChannelLayout channel_layout = CHANNEL_LAYOUT_NONE;
  int64_t samples_per_channel = -1;
  int16_t bits_per_sample = -1;

  std::optional<uint64_t> codec_delay_ns;
  std::optional<uint64_t> seek_preroll_ns;
};

struct VideoTrackInfo {
  int32_t stride = -1;
  int32_t width = -1;
  int32_t height = -1;
  int16_t rotation = -1;

  PixelFormat pixel_format = PixelFormat::AVE_PIX_FMT_NONE;
  ColorSpace color_space;
  FieldOrder field_order = FieldOrder::kUNSPECIFIED;

  std::pair<int32_t, int32_t> frame_rate = {0, 1};
  std::pair<int32_t, int32_t> sample_aspect_ratio = {1, 1};

  // Largest coded size requested for in-band adaptive playback.
  int32_t adaptive_width = 0;
  int32_t adaptive_height = 0;
};

struct SubtitleFont {
  std::string name;
  std::shared_ptr<const base::Buffer> data;
};

struct OtherTrackInfo {};

enum TrackDisposition : uint32_t {
  kTrackDefault = 1 << 0,
  kTrackForced = 1 << 1,
  kTrackCommentary = 1 << 2,
  kTrackHearingImpaired = 1 << 3,
  kTrackVisualImpaired = 1 << 4,
};

struct TrackDescription {
  std::optional<uint64_t> id;
  std::string language = "und";
  std::string title;
  std::string handler_name;
  std::string codec_tag;
  uint32_t disposition = 0;
};

struct MediaTrackInfo {
  std::shared_ptr<const DrmInitData> drm;
  explicit MediaTrackInfo(MediaType type) : track_type(type) {
    if (track_type == MediaType::AUDIO) {
      track_info = AudioTrackInfo();
    } else if (track_type == MediaType::VIDEO) {
      track_info = VideoTrackInfo();
    } else {
      track_info = OtherTrackInfo();
    }
  }
  AudioTrackInfo& audio() { return std::get<AudioTrackInfo>(track_info); }
  VideoTrackInfo& video() { return std::get<VideoTrackInfo>(track_info); }

  const AudioTrackInfo& audio() const {
    return std::get<AudioTrackInfo>(track_info);
  }
  const VideoTrackInfo& video() const {
    return std::get<VideoTrackInfo>(track_info);
  }

  TrackDescription description;
  CodecId codec_id = CodecId::AVE_CODEC_ID_NONE;
  base::TimeDelta duration = base::TimeDelta::Zero();
  int64_t bitrate_bps = -1;
  int32_t codec_profile = -1;
  int32_t codec_level = -1;
  std::pair<int32_t, int32_t> time_base = {0, 1};
  std::shared_ptr<base::Buffer> private_data;
  std::shared_ptr<const std::vector<SubtitleFont>> subtitle_fonts;
  MediaType track_type = MediaType::UNKNOWN;
  std::variant<OtherTrackInfo, AudioTrackInfo, VideoTrackInfo> track_info;
};

/*******************************************************/
MediaType CodecMediaType(CodecId codec_id);

}  // namespace media
}  // namespace ave
#endif /* !MEDIA_UTILS_H */
