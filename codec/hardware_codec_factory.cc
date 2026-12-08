/*
 * hardware_codec_factory.cc
 * Copyright (C) 2025 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "hardware_codec_factory.h"

#include "base/logging.h"

#if defined(AVE_ANDROID)
#include "android/android_ndk_media_codec_factory.h"
#endif

namespace ave {
namespace media {

HardwareCodecFactory::HardwareCodecFactory() {
#if defined(AVE_ANDROID)
  platform_factory_ = std::make_shared<AndroidNdkMediaCodecFactory>();
  AVE_LOG(LS_VERBOSE)
      << "HardwareCodecFactory: using AndroidNdkMediaCodecFactory";
#else
  AVE_LOG(LS_INFO)
      << "HardwareCodecFactory: no platform hardware codec available";
#endif
}

HardwareCodecFactory::~HardwareCodecFactory() = default;

std::vector<CodecInfo> HardwareCodecFactory::GetSupportedCodecs() {
  if (platform_factory_) {
    return platform_factory_->GetSupportedCodecs();
  }
  return {};
}

bool HardwareCodecFactory::SupportsTunnel(const CodecConfig& config) {
  return platform_factory_ && platform_factory_->SupportsTunnel(config);
}

std::shared_ptr<Codec> HardwareCodecFactory::CreateCodec(
    const CodecConfig& config) {
  return platform_factory_ ? platform_factory_->CreateCodec(config) : nullptr;
}

}  // namespace media
}  // namespace ave
