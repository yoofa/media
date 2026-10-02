#include "media/audio/audio.h"
#include "media/audio/playback_position_unwrapper.h"

#include "test/gtest.h"

namespace ave::media {

TEST(AudioTimestampTest, DefaultsToUnknown) {
  const AudioTimestamp timestamp;
  EXPECT_EQ(timestamp.framePosition, 0);
  EXPECT_EQ(timestamp.timeNs, 0);
  EXPECT_EQ(timestamp.quality, AudioTimestampQuality::UNKNOWN);
}

TEST(PlaybackPositionUnwrapperTest, ExtendsAcrossWrap) {
  PlaybackPositionUnwrapper unwrapper;
  constexpr int64_t kRange = int64_t{1} << 32;
  EXPECT_EQ(unwrapper.Extend(UINT32_MAX), kRange - 1);
  EXPECT_EQ(unwrapper.Extend(3), kRange + 3);
  EXPECT_EQ(unwrapper.Extend(UINT32_MAX), kRange - 1);
  EXPECT_EQ(unwrapper.Extend(4), kRange + 4);
}

TEST(PlaybackPositionUnwrapperTest, AllowsSmallRegressions) {
  PlaybackPositionUnwrapper unwrapper;
  EXPECT_EQ(unwrapper.Extend(10), 10);
  EXPECT_EQ(unwrapper.Extend(9), 9);
}

TEST(PlaybackPositionUnwrapperTest, ResetClearsWrapOffset) {
  PlaybackPositionUnwrapper unwrapper;
  unwrapper.Extend(UINT32_MAX);
  unwrapper.Extend(3);
  unwrapper.Reset();
  EXPECT_EQ(unwrapper.Extend(4), 4);
}

}  // namespace ave::media
