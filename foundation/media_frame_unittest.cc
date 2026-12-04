/*
 * Copyright (C) 2026 The aspect-oriented-express Authors.
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "media/foundation/media_frame.h"

#include "test/gtest.h"

namespace ave::media {
namespace {

TEST(MediaFrameTest, CopyKeepsIndependentMetadataAndSharesBuffer) {
  auto frame = MediaFrame::Create(8, MediaType::VIDEO);
  frame.meta()->SetWidth(1920).SetPts(base::Timestamp::Millis(10));

  const MediaFrame copy(frame);
  frame.meta()->SetWidth(640).SetPts(base::Timestamp::Millis(20));

  EXPECT_EQ(copy.meta()->stream_type(), MediaType::VIDEO);
  EXPECT_EQ(copy.meta()->width(), 1920);
  EXPECT_EQ(copy.meta()->pts(), base::Timestamp::Millis(10));
  EXPECT_EQ(copy.data(), frame.data());
}

}  // namespace
}  // namespace ave::media
