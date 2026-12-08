// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>

#include "audio_config_jni.h"

#include "jni_headers/media/android/generated_media_jni/AudioConfig_jni.h"

namespace ave::media {
namespace {
int ToAudioSinkEncoding(audio_format_t format) {
  // Must match AudioSink.ENCODING_* constants in AudioSink.java
  switch (format) {
    case AUDIO_FORMAT_PCM_16_BIT:
      return 1;  // ENCODING_PCM_16BIT
    case AUDIO_FORMAT_PCM_FLOAT:
      return 2;  // ENCODING_PCM_FLOAT
    case AUDIO_FORMAT_PCM_8_BIT:
      return 3;  // ENCODING_PCM_8BIT
    case AUDIO_FORMAT_PCM_32_BIT:
      return 4;  // ENCODING_PCM_32BIT
    case AUDIO_FORMAT_AC3:
      return 10;  // ENCODING_AC3
    case AUDIO_FORMAT_E_AC3:
    case AUDIO_FORMAT_E_AC3_JOC:
      return 11;  // ENCODING_E_AC3
    case AUDIO_FORMAT_DTS:
      return 12;  // ENCODING_DTS
    case AUDIO_FORMAT_DTS_HD:
      return 13;  // ENCODING_DTS_HD
    case AUDIO_FORMAT_AAC_LC:
      return 14;  // ENCODING_AAC_LC
    case AUDIO_FORMAT_DOLBY_TRUEHD:
      return 15;  // ENCODING_DOLBY_TRUEHD
    case AUDIO_FORMAT_AC4:
      return 17;  // ENCODING_AC4
    default:
      // For any AAC variant, use AAC_LC passthrough
      if ((format & AUDIO_FORMAT_MAIN_MASK) == AUDIO_FORMAT_AAC ||
          (format & AUDIO_FORMAT_MAIN_MASK) == AUDIO_FORMAT_AAC_ADTS ||
          (format & AUDIO_FORMAT_MAIN_MASK) == AUDIO_FORMAT_AAC_LATM) {
        return 14;  // ENCODING_AAC_LC
      }
      return -1;
  }
}

}  // namespace
}  // namespace ave::media

namespace jni_zero {
template <>
ScopedJavaLocalRef<jobject> ToJniType<ave::media::AudioConfig>(
    JNIEnv* env,
    const ave::media::AudioConfig& obj) {
  const auto& info = obj.offload_info;
  auto offload = ave::media::jni::Java_OffloadInfo_Constructor(
      env, info.version, info.size, static_cast<jint>(info.sample_rate),
      info.channel_layout, static_cast<jint>(info.format),
      static_cast<jint>(info.bit_rate), info.duration_us, info.has_video,
      info.is_streaming, static_cast<jint>(info.bit_width),
      static_cast<jint>(info.offload_buffer_size), info.content_id,
      info.sync_id);
  return ave::media::jni::Java_AudioConfig_Constructor(
      env, static_cast<jint>(obj.sample_rate), obj.channel_layout,
      static_cast<jint>(obj.format), offload, static_cast<jint>(obj.frame_size),
      obj.hw_av_sync, obj.audio_session_id,
      ave::media::ChannelLayoutToChannelCount(obj.channel_layout),
      ave::media::ToAudioSinkEncoding(obj.format));
}
}  // namespace jni_zero
