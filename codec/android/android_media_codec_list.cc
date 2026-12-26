// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>

#include "android_media_codec_list.h"

#include <media/NdkMediaCodecInfo.h>
#include <media/NdkMediaCodecStore.h>
#include <media/NdkMediaFormat.h>

#include <array>
#include <iterator>
#include <string_view>
#include <utility>

#include "base/android/jni/jni_string.h"
#include "base/android/jni/jvm.h"
#include "base/logging.h"
#include "jni_headers/media/android/generated_media_jni/MediaCodecListBridge_jni.h"
#include "media/foundation/android_codec_profile_level.h"
#include "media/foundation/media_mimes.h"

namespace ave::media {

class MediaCodecListProvider {
 public:
  virtual ~MediaCodecListProvider() = default;
  virtual std::vector<CodecInfo> GetSupportedCodecs() const = 0;
  virtual std::vector<std::string> FindMatchingCodecs(
      const CodecConfig& config) const = 0;
};

namespace {

using FormatKeys = std::vector<std::pair<std::string, int32_t>>;

MediaType MediaTypeForMime(std::string_view mime) {
  if (mime.starts_with("video/")) {
    return MediaType::VIDEO;
  }
  if (mime.starts_with("audio/")) {
    return MediaType::AUDIO;
  }
  return MediaType::UNKNOWN;
}

FormatKeys GetFormatKeys(const CodecConfig& config, std::string_view mime) {
  FormatKeys keys;
  const auto add = [&](const char* name, int64_t value) {
    if (value > 0 && value <= INT32_MAX) {
      keys.emplace_back(name, static_cast<int32_t>(value));
    }
  };
  if (!config.info.is_encoder) {
    keys.emplace_back(
        "feature-secure-playback",
        config.crypto ? config.crypto->RequiresSecureDecoder(std::string(mime))
                      : config.info.requires_secure_playback);
    keys.emplace_back("feature-tunneled-playback",
                      config.tunnel_audio_session_id > 0 ? 1 : 0);
  }
  if (!config.format) {
    return keys;
  }

  const auto& format = *config.format;
  if (format.stream_type() == MediaType::AUDIO) {
    add("sample-rate", format.sample_rate());
    add("channel-count", ChannelLayoutToChannelCount(format.channel_layout()));
  } else if (format.stream_type() == MediaType::VIDEO) {
    const auto* track = config.format->track_info();
    if (!config.info.is_encoder && track &&
        track->track_type == MediaType::VIDEO &&
        track->video().adaptive_width > 0 &&
        track->video().adaptive_height > 0) {
      add("feature-adaptive-playback", 1);
      add("width", track->video().adaptive_width);
      add("height", track->video().adaptive_height);
    } else {
      add("width", format.width());
      add("height", format.height());
    }
    add("frame-rate", format.fps());
    const auto transfer = format.color_space().transfer();
    const bool pq = transfer == ColorSpace::TransferID::kSMPTEST2084;
    const bool hlg = transfer == ColorSpace::TransferID::kARIB_STD_B67;
    if (pq || hlg) {
      add("color-transfer", pq ? 6 : 7);  // Android ST2084 / HLG.
    }
    if (format.color_space().primaries() == ColorSpace::PrimaryID::kBT2020) {
      add("color-standard", 6);  // Android BT.2020.
    }

    if (config.info.is_encoder) {
      add("profile", format.codec_profile());
      add("level", format.codec_level());
    } else if (mime == MEDIA_MIMETYPE_VIDEO_DOLBY_VISION) {
      add("profile", AndroidDolbyVisionProfile(format.codec_profile()));
      add("level", AndroidDolbyVisionLevel(format.codec_level()));
    } else if (mime == MEDIA_MIMETYPE_VIDEO_HEVC) {
      const int profile = format.codec_profile();
      if (pq || hlg) {
        add("profile", pq ? android_codec::kHevcProfileMain10Hdr10
                          : android_codec::kHevcProfileMain10);
      } else if (profile >= 1 && profile <= 3 &&
                 format.mime() != MEDIA_MIMETYPE_VIDEO_DOLBY_VISION) {
        add("profile", 1 << (profile - 1));
      }
    } else if (mime == MEDIA_MIMETYPE_VIDEO_AV1) {
      if (pq || hlg) {
        add("profile", pq ? android_codec::kAv1ProfileMain10Hdr10
                          : android_codec::kAv1ProfileMain10);
      } else if (auto csd = config.format->private_data();
                 csd && csd->size() >= 4) {
        const auto* data = csd->data<uint8_t>();
        if (data[0] == 0x81 && (data[1] >> 5) == 0) {
          add("profile", data[2] & 0x40 ? android_codec::kAv1ProfileMain10
                                        : android_codec::kAv1ProfileMain8);
        }
      }
    } else if (mime == MEDIA_MIMETYPE_VIDEO_VP9 &&
               format.codec_profile() >= 0 && format.codec_profile() <= 3) {
      const int32_t profile = format.codec_profile();
      if (pq && profile >= 2) {
        add("profile", profile == 2 ? android_codec::kVp9Profile2Hdr
                                    : android_codec::kVp9Profile3Hdr);
      } else {
        add("profile", 1 << profile);
      }
    }
  }
  if (config.info.is_encoder) {
    add("bitrate", format.bitrate());
  }
  return keys;
}

class NdkCodecListProvider final : public MediaCodecListProvider {
 public:
  std::vector<CodecInfo> GetSupportedCodecs() const override {
    std::vector<CodecInfo> result;
    if (__builtin_available(android 36, *)) {
      const AMediaCodecSupportedMediaType* types = nullptr;
      size_t count = 0;
      if (AMediaCodecStore_getSupportedMediaTypes(&types, &count) !=
          AMEDIA_OK) {
        return result;
      }
      for (size_t i = 0; i < count; ++i) {
        const auto& type = types[i];
        for (bool encoder : {false, true}) {
          const auto mode = encoder
                                ? AMediaCodecSupportedMediaType::FLAG_ENCODER
                                : AMediaCodecSupportedMediaType::FLAG_DECODER;
          if (!(type.mMode & mode)) {
            continue;
          }
          ForEach(
              type.mMediaType, encoder, {}, [&](const AMediaCodecInfo* info) {
                const char* name = AMediaCodecInfo_getCanonicalName(info);
                if (name) {
                  result.push_back(
                      {.name = name,
                       .mime = type.mMediaType,
                       .media_type = MediaTypeForMime(type.mMediaType),
                       .is_encoder = encoder,
                       .hardware_accelerated =
                           AMediaCodecInfo_getMediaCodecInfoType(info) ==
                           AMediaCodecType_HARDWARE_ACCELERATED,
                       .requires_secure_playback =
                           AMediaCodecInfo_isFeatureRequired(
                               info, AMediaCodecInfo_FEATURE_SecurePlayback) ==
                           1});
                }
              });
        }
      }
    }
    return result;
  }

  std::vector<std::string> FindMatchingCodecs(
      const CodecConfig& config) const override {
    std::vector<std::string> result;
    if (__builtin_available(android 36, *)) {
      const auto mime = config.GetMime();
      ForEach(mime, config.info.is_encoder, GetFormatKeys(config, mime),
              [&](const AMediaCodecInfo* info) {
                if (const char* name = AMediaCodecInfo_getCanonicalName(info)) {
                  result.emplace_back(name);
                }
              });
    }
    return result;
  }

 private:
  template <typename Callback>
  static void ForEach(const std::string& mime,
                      bool encoder,
                      const FormatKeys& keys,
                      Callback callback) {
    if (mime.empty()) {
      return;
    }
    if (__builtin_available(android 36, *)) {
      std::unique_ptr<AMediaFormat, decltype(&AMediaFormat_delete)> format(
          AMediaFormat_new(), AMediaFormat_delete);
      if (!format) {
        return;
      }
      AMediaFormat_setString(format.get(), AMEDIAFORMAT_KEY_MIME, mime.c_str());
      for (const auto& [key, value] : keys) {
        AMediaFormat_setInt32(format.get(), key.c_str(), value);
      }

      const AMediaCodecInfo* info = nullptr;
      auto find_next = encoder ? AMediaCodecStore_findNextEncoderForFormat
                               : AMediaCodecStore_findNextDecoderForFormat;
      while (find_next(format.get(), &info) == AMEDIA_OK && info) {
        callback(info);
      }
    }
  }
};

class JavaCodecListProvider final : public MediaCodecListProvider {
 public:
  std::vector<CodecInfo> GetSupportedCodecs() const override {
    auto* env = ave::jni::AttachCurrentThreadIfNeeded();
    const auto fields = jni::Java_MediaCodecListBridge_getCodecInfos(env);
    std::vector<CodecInfo> result;
    for (size_t i = 0; i + 4 < fields.size(); i += 5) {
      result.push_back({.name = fields[i],
                        .mime = fields[i + 1],
                        .media_type = MediaTypeForMime(fields[i + 1]),
                        .is_encoder = fields[i + 2] == "1",
                        .hardware_accelerated = fields[i + 3] == "1",
                        .requires_secure_playback = fields[i + 4] == "1"});
    }
    return result;
  }

  std::vector<std::string> FindMatchingCodecs(
      const CodecConfig& config) const override {
    const auto mime = config.GetMime();
    if (mime.empty()) {
      return {};
    }
    std::vector<std::string> names;
    std::vector<int32_t> values;
    for (const auto& [key, value] : GetFormatKeys(config, mime)) {
      names.push_back(key);
      values.push_back(value);
    }
    return jni::Java_MediaCodecListBridge_findMatchingCodecs(
        ave::jni::AttachCurrentThreadIfNeeded(), mime, names, values,
        config.info.is_encoder);
  }
};

}  // namespace

int32_t AndroidDolbyVisionProfile(int32_t profile) {
  // Dolby Vision configuration record numbers mapped to Android profile flags.
  switch (profile) {
    case 1:
      return android_codec::kDolbyVisionProfileDvavPen;
    case 3:
      return android_codec::kDolbyVisionProfileDvheDen;
    case 4:
      return android_codec::kDolbyVisionProfileDvheDtr;
    case 5:
      return android_codec::kDolbyVisionProfileDvheStn;
    case 6:
      return android_codec::kDolbyVisionProfileDvheDth;
    case 7:
      return android_codec::kDolbyVisionProfileDvheDtb;
    case 8:
      return android_codec::kDolbyVisionProfileDvheSt;
    case 9:
      return android_codec::kDolbyVisionProfileDvavSe;
    case 10:
      return android_codec::kDolbyVisionProfileDvav110;
    default:
      return 0;
  }
}

int32_t AndroidDolbyVisionLevel(int32_t level) {
  constexpr std::array<int32_t, 13> kLevels = {
      0,
      android_codec::kDolbyVisionLevelHd24,
      android_codec::kDolbyVisionLevelHd30,
      android_codec::kDolbyVisionLevelFhd24,
      android_codec::kDolbyVisionLevelFhd30,
      android_codec::kDolbyVisionLevelFhd60,
      android_codec::kDolbyVisionLevelUhd24,
      android_codec::kDolbyVisionLevelUhd30,
      android_codec::kDolbyVisionLevelUhd48,
      android_codec::kDolbyVisionLevelUhd60,
      android_codec::kDolbyVisionLevelUhd120,
      android_codec::kDolbyVisionLevel8k30,
      android_codec::kDolbyVisionLevel8k60,
  };
  return level >= 0 && level < std::ssize(kLevels) ? kLevels[level] : 0;
}

AndroidMediaCodecList& AndroidMediaCodecList::GetInstance() {
  static AndroidMediaCodecList instance;
  return instance;
}

AndroidMediaCodecList::AndroidMediaCodecList() {
  if (__builtin_available(android 36, *)) {
    provider_ = std::make_unique<NdkCodecListProvider>();
    AVE_LOG(LS_INFO) << "AndroidMediaCodecList: using NDK codec store";
  } else if (ave::jni::GetJVM()) {
    provider_ = std::make_unique<JavaCodecListProvider>();
    AVE_LOG(LS_INFO) << "AndroidMediaCodecList: using Java codec list";
  }
}

AndroidMediaCodecList::~AndroidMediaCodecList() = default;

bool AndroidMediaCodecList::IsAvailable() const {
  return provider_ != nullptr;
}

std::vector<CodecInfo> AndroidMediaCodecList::GetSupportedCodecs() const {
  return provider_ ? provider_->GetSupportedCodecs() : std::vector<CodecInfo>{};
}

std::vector<std::string> AndroidMediaCodecList::FindMatchingCodecs(
    const CodecConfig& config) const {
  return provider_ ? provider_->FindMatchingCodecs(config)
                   : std::vector<std::string>{};
}

}  // namespace ave::media
