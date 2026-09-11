#include "media/audio/audio_timestamp_tracker.h"

#include "test/gtest.h"

namespace ave::media {
namespace {

TEST(AudioTimestampTest, DefaultsToUnknown) {
  AudioTimestamp timestamp;
  EXPECT_EQ(timestamp.framePosition, 0);
  EXPECT_EQ(timestamp.timeNs, 0);
  EXPECT_EQ(timestamp.quality, AudioTimestampQuality::UNKNOWN);
}

TEST(AudioTimestampTest, Preserves64BitPositionAndCorrelatedTime) {
  AudioTimestampTracker tracker;
  AudioTimestamp timestamp;
  constexpr int64_t kPosition = (int64_t{1} << 33) + 123;
  ASSERT_EQ(tracker.Observe({kPosition, 456, AudioTimestampQuality::HARDWARE},
                            &timestamp),
            OK);
  EXPECT_EQ(timestamp.framePosition, kPosition);
  EXPECT_EQ(timestamp.timeNs, 456);
  EXPECT_EQ(timestamp.quality, AudioTimestampQuality::HARDWARE);
}

TEST(AudioTimestampTest, ExtendsWrapAcrossQualityChanges) {
  AudioTimestampTracker tracker;
  AudioTimestamp timestamp;
  constexpr int64_t kRange = int64_t{1} << 32;
  ASSERT_EQ(tracker.Observe({kRange - 2, 100, AudioTimestampQuality::SYSTEM},
                            &timestamp, true),
            OK);
  ASSERT_EQ(tracker.Observe({3, 200, AudioTimestampQuality::ESTIMATED},
                            &timestamp, true),
            OK);
  EXPECT_EQ(timestamp.framePosition, kRange + 3);
  EXPECT_EQ(timestamp.timeNs, 200);
  // A delayed timestamp from before the wrap must not become another wrap.
  EXPECT_EQ(tracker.Observe({kRange - 1, 150, AudioTimestampQuality::SYSTEM},
                            &timestamp, true),
            INVALID_OPERATION);
  ASSERT_EQ(tracker.Observe({4, 201, AudioTimestampQuality::SYSTEM}, &timestamp,
                            true),
            OK);
  EXPECT_EQ(timestamp.framePosition, kRange + 4);
}

TEST(AudioTimestampTest, RejectsRegressionWithoutChangingOutput) {
  AudioTimestampTracker tracker;
  AudioTimestamp timestamp;
  ASSERT_EQ(tracker.Observe({100, 200, AudioTimestampQuality::SYSTEM},
                            &timestamp, true),
            OK);
  EXPECT_EQ(tracker.Observe({99, 201, AudioTimestampQuality::ESTIMATED},
                            &timestamp, true),
            INVALID_OPERATION);
  EXPECT_EQ(
      tracker.Observe({101, 199, AudioTimestampQuality::HARDWARE}, &timestamp),
      INVALID_OPERATION);
  EXPECT_EQ(timestamp.framePosition, 100);
  EXPECT_EQ(timestamp.timeNs, 200);
  EXPECT_EQ(timestamp.quality, AudioTimestampQuality::SYSTEM);
}

TEST(AudioTimestampTest, ResetStartsNewEpoch) {
  AudioTimestampTracker tracker;
  AudioTimestamp timestamp;
  ASSERT_EQ(
      tracker.Observe({12345, 200, AudioTimestampQuality::SYSTEM}, &timestamp),
      OK);
  tracker.Reset();
  ASSERT_EQ(
      tracker.Observe({0, 300, AudioTimestampQuality::ESTIMATED}, &timestamp),
      OK);
  EXPECT_EQ(timestamp.framePosition, 0);
}

TEST(AudioTimestampTest, RejectsInvalidObservations) {
  AudioTimestampTracker tracker;
  AudioTimestamp timestamp;
  EXPECT_EQ(tracker.Observe({}, nullptr), BAD_VALUE);
  EXPECT_EQ(tracker.Observe({}, &timestamp), INVALID_OPERATION);
  EXPECT_EQ(
      tracker.Observe({-1, 100, AudioTimestampQuality::SYSTEM}, &timestamp),
      INVALID_OPERATION);
  EXPECT_EQ(tracker.Observe({0, 0, AudioTimestampQuality::SYSTEM}, &timestamp),
            INVALID_OPERATION);
  EXPECT_EQ(timestamp.quality, AudioTimestampQuality::UNKNOWN);
}

}  // namespace
}  // namespace ave::media
