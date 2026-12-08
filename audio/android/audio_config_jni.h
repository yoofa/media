// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>

#ifndef MEDIA_AUDIO_ANDROID_AUDIO_CONFIG_JNI_H_
#define MEDIA_AUDIO_ANDROID_AUDIO_CONFIG_JNI_H_

#include "media/audio/audio.h"
#include "third_party/jni_zero/type_conversions.h"

namespace jni_zero {
template <>
ScopedJavaLocalRef<jobject> ToJniType<ave::media::AudioConfig>(
    JNIEnv* env,
    const ave::media::AudioConfig& obj);
}  // namespace jni_zero

#endif  // MEDIA_AUDIO_ANDROID_AUDIO_CONFIG_JNI_H_
