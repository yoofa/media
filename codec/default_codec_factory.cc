/*
 * default_codec_factory.cc
 * Copyright (C) 2025 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "default_codec_factory.h"

#include "base/logging.h"

namespace ave {
namespace media {

DefaultCodecFactory::DefaultCodecFactory() {
  software_factory_ = std::make_shared<SoftwareCodecFactory>();
  hardware_factory_ = std::make_shared<HardwareCodecFactory>();
  AVE_LOG(LS_VERBOSE) << "DefaultCodecFactory: created with software("
                      << software_factory_->name() << ") and hardware("
                      << hardware_factory_->name() << ") factories";
}

DefaultCodecFactory::~DefaultCodecFactory() = default;

std::vector<CodecInfo> DefaultCodecFactory::GetSupportedCodecs() {
  std::vector<CodecInfo> codecs;
  auto hw_codecs = hardware_factory_->GetSupportedCodecs();
  codecs.insert(codecs.end(), hw_codecs.begin(), hw_codecs.end());

  auto sw_codecs = software_factory_->GetSupportedCodecs();
  codecs.insert(codecs.end(), sw_codecs.begin(), sw_codecs.end());
  return codecs;
}

bool DefaultCodecFactory::SupportsTunnel(const CodecConfig& config) {
  return hardware_factory_->SupportsTunnel(config);
}

std::shared_ptr<Codec> DefaultCodecFactory::CreateCodec(
    const CodecConfig& config) {
  if (config.crypto || config.tunnel_audio_session_id != 0) {
    return hardware_factory_->CreateCodec(config);
  }

  const auto mime = config.GetMime();
  const bool is_audio = mime.empty()
                            ? (config.info.media_type == MediaType::AUDIO ||
                               (config.format && config.format->stream_type() ==
                                                     MediaType::AUDIO))
                            : mime.starts_with("audio/");
  if (is_audio) {
    if (auto codec = software_factory_->CreateCodec(config)) {
      return codec;
    }
    return hardware_factory_->CreateCodec(config);
  }

  if (auto codec = hardware_factory_->CreateCodec(config)) {
    return codec;
  }
  return software_factory_->CreateCodec(config);
}

}  // namespace media
}  // namespace ave
