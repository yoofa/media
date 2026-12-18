#ifndef AVE_MEDIA_FOUNDATION_DRM_INFO_H_
#define AVE_MEDIA_FOUNDATION_DRM_INFO_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ave::media {
using DrmUuid = std::array<uint8_t, 16>;

inline constexpr DrmUuid kWidevineUuid{0xed, 0xef, 0x8b, 0xa9, 0x79, 0xd6,
                                       0x4a, 0xce, 0xa3, 0xc8, 0x27, 0xdc,
                                       0xd5, 0x1d, 0x21, 0xed};
inline constexpr DrmUuid kClearKeyUuid{0xe2, 0x71, 0x9d, 0x58, 0xa9, 0x85,
                                       0xb3, 0xc9, 0x78, 0x1a, 0xb0, 0x30,
                                       0xaf, 0x78, 0xd3, 0x0e};
inline constexpr DrmUuid kCommonPsshUuid{0x10, 0x77, 0xef, 0xec, 0xc0, 0xb2,
                                         0x4d, 0x02, 0xac, 0xe3, 0x3c, 0x1e,
                                         0x52, 0xe2, 0xfb, 0x4b};

struct DrmInitData {
  struct SchemeData {
    DrmUuid uuid{};
    std::vector<uint8_t> data;
    std::string mime = "video/mp4";
    bool operator==(const SchemeData&) const = default;
  };
  std::vector<SchemeData> schemes;
  DrmUuid default_kid{};
  // Distinct sample keys for a single ClearKey request on indexed files.
  std::vector<DrmUuid> key_ids;
};

struct CryptoInfo {
  struct SubSample {
    uint32_t clear_bytes;
    uint32_t encrypted_bytes;
    bool operator==(const SubSample&) const = default;
  };
  enum class Mode { kAesCtr, kAesCbc };
  Mode mode = Mode::kAesCtr;
  uint8_t encrypt_blocks = 0;
  uint8_t skip_blocks = 0;
  DrmUuid kid{};
  std::array<uint8_t, 16> iv{};
  std::vector<SubSample> subsamples;

  bool operator==(const CryptoInfo&) const = default;

  bool MatchesSize(size_t size) const {
    uint64_t total = 0;
    for (const auto& sub : subsamples) {
      total += uint64_t{sub.clear_bytes} + sub.encrypted_bytes;
    }
    return !subsamples.empty() && total == size;
  }
};
}  // namespace ave::media
#endif
