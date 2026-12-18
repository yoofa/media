#ifndef AVE_MEDIA_CRYPTO_H_
#define AVE_MEDIA_CRYPTO_H_

#include <memory>
#include <string>
#include "base/errors.h"
#include "media/foundation/drm_info.h"
#ifdef __ANDROID__
struct AMediaCrypto;
#endif

namespace ave::media {
class Crypto {
 public:
  virtual ~Crypto() = default;
  // WOULD_BLOCK holds the sample until a session notification.
  virtual status_t EnsureKey(const CryptoInfo&,
                             const std::shared_ptr<const DrmInitData>&,
                             bool rejected) {
    return rejected ? status_t{INVALID_OPERATION} : status_t{OK};
  }
  virtual bool RequiresSecureDecoder(const std::string& mime) const = 0;
#ifdef __ANDROID__
  virtual AMediaCrypto* GetMediaCrypto() const = 0;
#endif
};
}  // namespace ave::media
#endif
