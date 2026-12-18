#ifndef AVE_MEDIA_ISOBMFF_COMMON_ENCRYPTION_H_
#define AVE_MEDIA_ISOBMFF_COMMON_ENCRYPTION_H_

#include <memory>
#include <vector>

#include "box_reader.h"
#include "media/foundation/drm_info.h"

namespace ave::isobmff {
struct SampleProtection {
  media::CryptoInfo defaults;
  uint8_t iv_size = 0;
  bool encrypted = true;
};

struct Protection {
  bool has_clear_alternate = false;
  uint32_t scheme = 0;
  SampleProtection tenc;
  std::vector<SampleProtection> groups;
  uint32_t default_group = 0;
};

struct EncryptionBoxes {
  bool fragment = false;
  BoxHeader sgpd{};
  BoxHeader sbgp{};
  BoxHeader senc{};
  BoxHeader saiz{};
  BoxHeader saio{};
  // Multiple saio entries correspond to stbl chunks or traf runs.
  std::vector<uint32_t> group_samples;
  bool Add(DataSourceBase* source, const BoxHeader& box);
};

using SampleCrypto = std::shared_ptr<const media::CryptoInfo>;
status_t ReadProtection(DataSourceBase* source,
                        off64_t alternate_size,
                        const BoxHeader& entry,
                        uint32_t& type,
                        Protection& protection);
status_t ReadPssh(DataSourceBase* source,
                  const BoxHeader& box,
                  std::vector<media::DrmInitData::SchemeData>& schemes);
status_t ReadEncryption(DataSourceBase* source,
                        const EncryptionBoxes& boxes,
                        off64_t base_offset,
                        Protection& protection,
                        size_t count,
                        std::vector<SampleCrypto>& samples);
}  // namespace ave::isobmff
#endif
