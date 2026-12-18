#include "../common_encryption.h"

#include <array>
#include <cstring>
#include <utility>
#include "../box_types.h"
#include "../fragmented_mp4_parser.h"
#include "media/foundation/media_errors.h"
#include "test/gtest.h"

namespace ave::isobmff {
namespace {
class AuxiliaryData final : public DataSourceBase {
 public:
  status_t InitCheck() const override { return OK; }
  status_t GetSize(off64_t* size) override {
    *size = static_cast<off64_t>(bytes.size());
    return OK;
  }
  ssize_t ReadAt(off64_t offset, void* data, size_t size) override {
    if (offset < 0 || std::cmp_greater(offset, bytes.size()) ||
        size > bytes.size() - offset) {
      return 0;
    }
    std::memcpy(data, bytes.data() + offset, size);
    return static_cast<ssize_t>(size);
  }

  // Variable saiz records, version 1 saio with two 64-bit offsets.
  // Relative to base 40, the second record precedes the first on disk.
  std::array<uint8_t, 72> bytes{0, 0, 0, 0, 0, 0, 0, 0, 2, 8, 16, 1,  0, 0, 0,
                                0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0,  24, 0, 0, 0,
                                0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2,  0,  0, 0, 0,
                                0, 0, 0, 0, 1, 0, 4, 0, 0, 0, 16, 0,  0, 0, 0,
                                0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0,  0};
  EncryptionBoxes boxes{.saiz = {.offset = 0, .size = 11},
                        .saio = {.offset = 11, .size = 24},
                        .group_samples = {1, 1}};
  Protection protection{.scheme = FourCC('c', 'e', 'n', 'c'),
                        .tenc = {.iv_size = 8}};
};

TEST(SegmentIndexTest, HonorsFirstOffsetAndTrailingBoxes) {
  AuxiliaryData source;
  source.bytes.fill(0);
  const BoxHeader box{.size = 44, .header_size = 8};
  source.bytes[15] = 1;     // reference_ID
  source.bytes[19] = 10;    // timescale
  source.bytes[23] = 5;     // earliest_presentation_time
  source.bytes[27] = 8;     // first_offset
  source.bytes[31] = 1;     // reference_count
  source.bytes[35] = 12;    // referenced_size
  source.bytes[39] = 10;    // subsegment_duration
  source.bytes[40] = 0x90;  // type 1 SAP
  const auto bounds = ReadSegmentIndex(&source, box, 1, 72);
  ASSERT_EQ(bounds.size(), 2U);
  EXPECT_EQ(bounds.front().offset, 52);
  EXPECT_EQ(bounds.back().offset, 64);
  EXPECT_EQ(bounds.front().time_us, 500000);
  EXPECT_EQ(bounds.back().time_us, 1500000);
  EXPECT_TRUE(ReadSegmentIndex(&source, box, 1, 63).empty());
  source.bytes[32] = 0x80;
  EXPECT_TRUE(ReadSegmentIndex(&source, box, 1, 72).empty());
  const auto indirect = ReadSegmentIndex(&source, box, 1, 72, true);
  ASSERT_EQ(indirect.size(), 2U);
  EXPECT_TRUE(indirect.front().nested);
  EXPECT_EQ(indirect.back().offset, 64);
  source.bytes[32] = 0;
  source.bytes[27] = 29;
  EXPECT_TRUE(ReadSegmentIndex(&source, box, 1, 72).empty());
}

TEST(CommonEncryptionTest, CollectsDistinctPsshAcrossManyPeriods) {
  AuxiliaryData source;
  source.bytes.fill(0);
  source.bytes[3] = 33;
  std::memcpy(source.bytes.data() + 4, "pssh", 4);
  source.bytes[31] = 1;
  const BoxHeader box{.size = 33, .header_size = 8};
  std::vector<media::DrmInitData::SchemeData> schemes;
  for (uint8_t period = 0; period < 64; ++period) {
    source.bytes[32] = period;
    ASSERT_EQ(ReadPssh(&source, box, schemes), OK);
    ASSERT_EQ(ReadPssh(&source, box, schemes), OK);
  }
  ASSERT_EQ(schemes.size(), 64U);
  EXPECT_EQ(schemes.back().data.back(), 63);
}

TEST(CommonEncryptionTest, ResolvesRelativeOffsetsInSampleOrder) {
  AuxiliaryData source;
  std::vector<SampleCrypto> samples;
  ASSERT_EQ(
      ReadEncryption(&source, source.boxes, 40, source.protection, 2, samples),
      OK);
  ASSERT_EQ(samples.size(), 2U);
  EXPECT_EQ(samples[0]->iv.front(), 1);
  EXPECT_TRUE(samples[0]->subsamples.empty());
  EXPECT_EQ(samples[1]->iv.front(), 2);
  EXPECT_TRUE(samples[1]->MatchesSize(20));
}

TEST(CommonEncryptionTest, RejectsInvalidOffsetSizeAndSampleGrouping) {
  AuxiliaryData source;
  std::vector<SampleCrypto> samples;
  const auto read = [&] {
    samples.clear();
    return ReadEncryption(&source, source.boxes, 40, source.protection, 2,
                          samples);
  };
  source.bytes[19] = 0xff;
  EXPECT_EQ(read(), media::ERROR_MALFORMED);
  source.bytes[19] = 0;
  source.bytes[10] = 15;
  EXPECT_EQ(read(), media::ERROR_MALFORMED);
  source.bytes[10] = 16;
  source.boxes.group_samples = {1};
  EXPECT_EQ(read(), media::ERROR_MALFORMED);
}
TEST(CommonEncryptionTest, RejectsInvalidGroupAndRunBoundaries) {
  AuxiliaryData source;
  source.bytes.fill(0);
  // One fragment-local seig entry and an sbgp run selecting it.
  source.bytes[0] = 1;
  source.bytes[11] = 20;
  source.bytes[15] = 1;
  source.bytes[47] = 1;
  source.bytes[51] = 1;
  source.bytes[53] = 1;
  source.bytes[55] = 1;
  EncryptionBoxes boxes{.fragment = true,
                        .sgpd = {.offset = 0, .size = 36},
                        .sbgp = {.offset = 36, .size = 20}};
  std::vector<SampleCrypto> samples;
  const auto read = [&] {
    samples.clear();
    return ReadEncryption(&source, boxes, 0, source.protection, 1, samples);
  };
  ASSERT_EQ(read(), OK);
  ASSERT_EQ(samples.size(), 1U);
  EXPECT_FALSE(samples.front());
  source.bytes[55] = 2;
  EXPECT_EQ(read(), media::ERROR_MALFORMED);
  source.bytes[55] = 1;
  source.bytes[51] = 2;
  EXPECT_EQ(read(), media::ERROR_MALFORMED);
  source.bytes[51] = 1;
  source.bytes[11] = 21;
  EXPECT_EQ(read(), media::ERROR_MALFORMED);
}

TEST(CommonEncryptionTest, TrackGroupSurvivesFragmentsAndRestoresDefault) {
  AuxiliaryData source;
  source.bytes.fill(0);
  source.bytes[0] = 1;
  source.bytes[11] = 20;
  source.bytes[15] = 1;
  source.bytes[18] = 1;
  source.bytes[19] = 8;
  source.bytes[20] = 42;
  EncryptionBoxes track{.sgpd = {.offset = 0, .size = 36}};
  std::vector<SampleCrypto> samples;
  ASSERT_EQ(ReadEncryption(&source, track, 0, source.protection, 0, samples),
            OK);
  source.bytes.fill(0);
  source.bytes[11] = 2;
  source.bytes[15] = 1;
  source.bytes[19] = 1;
  source.bytes[23] = 1;
  source.bytes[35] = 2;
  EncryptionBoxes fragment{.fragment = true,
                           .sbgp = {.offset = 0, .size = 28},
                           .senc = {.offset = 28, .size = 24}};
  ASSERT_EQ(ReadEncryption(&source, fragment, 0, source.protection, 2, samples),
            OK);
  ASSERT_EQ(samples.size(), 2U);
  ASSERT_TRUE(samples.front());
  ASSERT_TRUE(samples.back());
  EXPECT_EQ(samples.front()->kid.front(), 42);
  EXPECT_EQ(samples.back()->kid, source.protection.tenc.defaults.kid);
}
}  // namespace
}  // namespace ave::isobmff
