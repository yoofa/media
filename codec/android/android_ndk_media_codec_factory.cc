/*
 * android_ndk_media_codec_factory.cc
 * Copyright (C) 2025 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "android_ndk_media_codec_factory.h"

#include <memory>

#include "base/logging.h"
#include "media/video/video_render.h"

#include "android_media_codec_list.h"
#include "android_ndk_media_codec.h"

namespace ave {

namespace media {

AndroidNdkMediaCodecFactory::AndroidNdkMediaCodecFactory() {
  AVE_LOG(LS_VERBOSE) << "AndroidNdkMediaCodecFactory: created";
}

AndroidNdkMediaCodecFactory::~AndroidNdkMediaCodecFactory() = default;

std::vector<CodecInfo> AndroidNdkMediaCodecFactory::GetSupportedCodecs() {
  return AndroidMediaCodecList::GetInstance().GetSupportedCodecs();
}

namespace {
bool CanUseTunnel(const CodecConfig& config) {
  if (__builtin_available(android 33, *)) {
    return config.tunnel_audio_session_id > 0 && !config.info.is_encoder &&
           config.GetMime().starts_with("video/") && config.video_render &&
           config.video_render->android_native_window() &&
           config.info.name.empty();
  }
  return false;
}
}  // namespace

bool AndroidNdkMediaCodecFactory::SupportsTunnel(const CodecConfig& config) {
  return CanUseTunnel(config) && !AndroidMediaCodecList::GetInstance()
                                      .FindMatchingCodecs(config)
                                      .empty();
}

std::shared_ptr<Codec> AndroidNdkMediaCodecFactory::CreateCodec(
    const CodecConfig& config) {
  const auto mime = config.GetMime();
  if (config.tunnel_audio_session_id > 0 && !CanUseTunnel(config)) {
    return nullptr;
  }
  if (config.crypto && (!config.info.name.empty() || config.info.is_encoder)) {
    return nullptr;
  }
  if (!config.info.name.empty()) {
    auto codec = std::make_shared<AndroidNdkMediaCodec>(
        config.info.name.c_str(), AndroidNdkMediaCodec::kCreatedByName,
        config.info.is_encoder);
    return codec->IsValid() ? codec : nullptr;
  }
  if (mime.empty()) {
    return nullptr;
  }
  const auto& list = AndroidMediaCodecList::GetInstance();
  if (!list.IsAvailable()) {
    if (config.crypto || config.tunnel_audio_session_id > 0) {
      return nullptr;
    }
    auto codec = std::make_shared<AndroidNdkMediaCodec>(
        mime.c_str(), AndroidNdkMediaCodec::kCreatedByMime,
        config.info.is_encoder);
    return codec->IsValid() ? codec : nullptr;
  }
  auto candidates = list.FindMatchingCodecs(config);
  if (candidates.empty()) {
    return nullptr;
  }
  auto codec = std::make_shared<AndroidNdkMediaCodec>(
      mime, config.info.is_encoder, std::move(candidates));
  return codec->IsValid() ? codec : nullptr;
}

}  // namespace media
}  // namespace ave
