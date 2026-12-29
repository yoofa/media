#include "media/codec/decoder_reuse.h"
#include <array>
#include "test/gtest.h"

namespace ave::media {
namespace {
using enum DecoderReuseResult;
std::shared_ptr<MediaMeta> Video(int width, uint8_t id) {
  auto video =
      MediaMeta::CreatePtr(MediaType::VIDEO, MediaMeta::FormatType::kTrack);
  const std::array<uint8_t, 15> config{1,   100, 0, 31, 255, 225, 0, 2,
                                       103, id,  1, 0,  2,   104, id};
  video->SetCodec(CodecId::AVE_CODEC_ID_H264)
      .SetMime("video/avc")
      .SetWidth(width)
      .SetHeight(240)
      .SetPrivateData(config.size(), config.data());
  return video;
}
TEST(DecoderReuseTest, IdenticalVideoNeedsFlushOnlyAtDiscontinuity) {
  auto original = Video(320, 1);
  auto next = Video(320, 1);
  EXPECT_EQ(EvaluateVideoDecoderReuse(original, next).result,
            kReuseWithoutReconfiguration);
  EXPECT_EQ(EvaluateVideoDecoderReuse(original, next, true).result,
            kReuseWithFlush);
  next->SetMime("video/hevc");
  EXPECT_EQ(EvaluateVideoDecoderReuse(original, next).result, kCannotReuse);
}
TEST(DecoderReuseTest, RejectsInvalidTrackAndOversizeOrTruncatedConfig) {
  auto original = Video(320, 1);
  EXPECT_EQ(EvaluateVideoDecoderReuse(nullptr, original).result, kCannotReuse);
  EXPECT_EQ(EvaluateVideoDecoderReuse(original, Video(640, 2)).result,
            kCannotReuse);
  auto next = Video(256, 2);
  const std::array<uint8_t, 8> broken{1, 100, 0, 31, 255, 225, 0, 2};
  next->SetPrivateData(broken.size(), broken.data());
  EXPECT_EQ(EvaluateVideoDecoderReuse(original, next).result, kCannotReuse);
}
#if !defined(AVE_ANDROID)
TEST(DecoderReuseTest, AvcSwitchSuppliesBothDirections) {
  auto original = Video(320, 1);
  auto next = Video(256, 2);
  auto result = EvaluateVideoDecoderReuse(original, next);
  EXPECT_EQ(result.result, kReuseWithReconfiguration);
  EXPECT_EQ(result.current_parameters,
            (std::vector<uint8_t>{0, 0, 0, 2, 103, 1, 0, 0, 0, 2, 104, 1}));
  EXPECT_EQ(result.next_parameters,
            (std::vector<uint8_t>{0, 0, 0, 2, 103, 2, 0, 0, 0, 2, 104, 2}));
  EXPECT_EQ(EvaluateVideoDecoderReuse(original, next, true).result,
            kCannotReuse);
}
#endif
}  // namespace
}  // namespace ave::media
