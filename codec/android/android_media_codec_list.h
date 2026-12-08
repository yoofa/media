// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>

#ifndef MEDIA_CODEC_ANDROID_ANDROID_MEDIA_CODEC_LIST_H_
#define MEDIA_CODEC_ANDROID_ANDROID_MEDIA_CODEC_LIST_H_

#include <memory>
#include <string>
#include <vector>

#include "../codec.h"

namespace ave::media {

class MediaCodecListProvider;

class AndroidMediaCodecList {
 public:
  static AndroidMediaCodecList& GetInstance();

  bool IsAvailable() const;
  std::vector<CodecInfo> GetSupportedCodecs() const;
  std::vector<std::string> FindMatchingCodecs(const CodecConfig& config) const;

  AndroidMediaCodecList(const AndroidMediaCodecList&) = delete;
  AndroidMediaCodecList& operator=(const AndroidMediaCodecList&) = delete;

 private:
  AndroidMediaCodecList();
  ~AndroidMediaCodecList();
  std::unique_ptr<MediaCodecListProvider> provider_;
};

// Android values for a Dolby Vision configuration record's profile and level.
int32_t AndroidDolbyVisionProfile(int32_t profile);
int32_t AndroidDolbyVisionLevel(int32_t level);

}  // namespace ave::media

#endif  // MEDIA_CODEC_ANDROID_ANDROID_MEDIA_CODEC_LIST_H_
