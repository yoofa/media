/*
 * ffmpeg_codec_factory.cc
 * Copyright (C) 2024 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/logging.h"

#include "../../modules/ffmpeg/ffmpeg_utils.h"
#include "ffmpeg_codec.h"
#include "ffmpeg_codec_factory.h"

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace ave {
namespace media {

FFmpegCodecFactory::FFmpegCodecFactory() = default;
FFmpegCodecFactory::FFmpegCodecFactory(bool /*use_simple_codec*/) {
  // Note: use_simple_codec parameter is now ignored since we only have one
  // implementation
}
FFmpegCodecFactory::~FFmpegCodecFactory() = default;

std::shared_ptr<Codec> FFmpegCodecFactory::CreateCodec(
    const CodecConfig& config) {
  const AVCodec* codec = nullptr;
  if (!config.info.name.empty()) {
    codec = config.info.is_encoder
                ? avcodec_find_encoder_by_name(config.info.name.c_str())
                : avcodec_find_decoder_by_name(config.info.name.c_str());
  } else {
    auto codec_id = config.codec_id;
    const auto mime = config.GetMime();
    if (codec_id == CodecId::AVE_CODEC_ID_NONE) {
      if (mime.empty()) {
        return nullptr;
      }
      codec_id = MimeToCodecId(mime.c_str());
    }
    const auto id = ffmpeg_utils::ConvertToFFmpegCodecId(codec_id);
    if (id != AV_CODEC_ID_NONE) {
      codec = config.info.is_encoder ? avcodec_find_encoder(id)
                                     : avcodec_find_decoder(id);
    }
  }
  return codec ? std::make_shared<FFmpegCodec>(codec, config.info.is_encoder)
               : nullptr;
}

std::vector<CodecInfo> FFmpegCodecFactory::GetSupportedCodecs() {
  if (!supported_codecs_.empty()) {
    return supported_codecs_;
  }

  void* iter = nullptr;
  const AVCodec* codec = nullptr;
  while ((codec = av_codec_iterate(&iter))) {
    CodecInfo info;
    info.name = codec->name;
    info.mime = ffmpeg_utils::AVCodecId2Mime(codec->id);

    // Determine media type
    if (codec->type == AVMEDIA_TYPE_VIDEO) {
      info.media_type = MediaType::VIDEO;
    } else if (codec->type == AVMEDIA_TYPE_AUDIO) {
      info.media_type = MediaType::AUDIO;
    } else {
      continue;  // Skip other types
    }

    info.is_encoder = av_codec_is_encoder(codec);
    info.hardware_accelerated =
        (codec->capabilities & AV_CODEC_CAP_HARDWARE) != 0;

    supported_codecs_.push_back(info);
  }

  return supported_codecs_;
}

}  // namespace media
}  // namespace ave
