/*
 * Copyright 2018 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef MEDIA_FOUNDATION_ANDROID_CODEC_PROFILE_LEVEL_H_
#define MEDIA_FOUNDATION_ANDROID_CODEC_PROFILE_LEVEL_H_

#include <stdint.h>

namespace ave::media::android_codec {

// MediaFormat values from AOSP's MediaCodecConstants.h. MediaMeta retains the
// original profile and level numbers reported by the stream.
inline constexpr int32_t kDolbyVisionProfileDvavPer = 0x1;
inline constexpr int32_t kDolbyVisionProfileDvavPen = 0x2;
inline constexpr int32_t kDolbyVisionProfileDvheDer = 0x4;
inline constexpr int32_t kDolbyVisionProfileDvheDen = 0x8;
inline constexpr int32_t kDolbyVisionProfileDvheDtr = 0x10;
inline constexpr int32_t kDolbyVisionProfileDvheStn = 0x20;
inline constexpr int32_t kDolbyVisionProfileDvheDth = 0x40;
inline constexpr int32_t kDolbyVisionProfileDvheDtb = 0x80;
inline constexpr int32_t kDolbyVisionProfileDvheSt = 0x100;
inline constexpr int32_t kDolbyVisionProfileDvavSe = 0x200;
inline constexpr int32_t kDolbyVisionProfileDvav110 = 0x400;

inline constexpr int32_t kDolbyVisionLevelHd24 = 0x1;
inline constexpr int32_t kDolbyVisionLevelHd30 = 0x2;
inline constexpr int32_t kDolbyVisionLevelFhd24 = 0x4;
inline constexpr int32_t kDolbyVisionLevelFhd30 = 0x8;
inline constexpr int32_t kDolbyVisionLevelFhd60 = 0x10;
inline constexpr int32_t kDolbyVisionLevelUhd24 = 0x20;
inline constexpr int32_t kDolbyVisionLevelUhd30 = 0x40;
inline constexpr int32_t kDolbyVisionLevelUhd48 = 0x80;
inline constexpr int32_t kDolbyVisionLevelUhd60 = 0x100;
inline constexpr int32_t kDolbyVisionLevelUhd120 = 0x200;
inline constexpr int32_t kDolbyVisionLevel8k30 = 0x400;
inline constexpr int32_t kDolbyVisionLevel8k60 = 0x800;

inline constexpr int32_t kHevcProfileMain10 = 0x2;
inline constexpr int32_t kHevcProfileMain10Hdr10 = 0x1000;
inline constexpr int32_t kHevcProfileMain10Hdr10Plus = 0x2000;

inline constexpr int32_t kAv1ProfileMain8 = 0x1;
inline constexpr int32_t kAv1ProfileMain10 = 0x2;
inline constexpr int32_t kAv1ProfileMain10Hdr10 = 0x1000;
inline constexpr int32_t kAv1ProfileMain10Hdr10Plus = 0x2000;

inline constexpr int32_t kVp9Profile2Hdr = 0x1000;
inline constexpr int32_t kVp9Profile3Hdr = 0x2000;
inline constexpr int32_t kVp9Profile2Hdr10Plus = 0x4000;
inline constexpr int32_t kVp9Profile3Hdr10Plus = 0x8000;

}  // namespace ave::media::android_codec

#endif  // MEDIA_FOUNDATION_ANDROID_CODEC_PROFILE_LEVEL_H_
