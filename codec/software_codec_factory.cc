/*
 * software_codec_factory.cc
 * Copyright (C) 2025 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "software_codec_factory.h"

#include "base/logging.h"
#include "opus/opus_codec.h"

namespace ave {
namespace media {

SoftwareCodecFactory::SoftwareCodecFactory() {
#ifdef AVE_FFMPEG_CODEC
  ffmpeg_factory_ = std::make_shared<FFmpegCodecFactory>();
#endif
}

SoftwareCodecFactory::~SoftwareCodecFactory() = default;

std::vector<CodecInfo> SoftwareCodecFactory::GetSupportedCodecs() {
  std::vector<CodecInfo> codecs;
#ifdef AVE_FFMPEG_CODEC
  if (ffmpeg_factory_) {
    codecs = ffmpeg_factory_->GetSupportedCodecs();
  }
#endif
  return codecs;
}

std::shared_ptr<Codec> SoftwareCodecFactory::CreateCodec(
    const CodecConfig& config) {
  if (config.info.name.empty() &&
      (config.codec_id == CodecId::AVE_CODEC_ID_OPUS ||
       config.GetMime() == "audio/opus")) {
    return std::make_shared<OpusCodec>(config.info.is_encoder);
  }
#ifdef AVE_FFMPEG_CODEC
  if (ffmpeg_factory_) {
    return ffmpeg_factory_->CreateCodec(config);
  }
#endif
  return nullptr;
}

}  // namespace media
}  // namespace ave
