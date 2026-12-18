#ifndef AVE_MEDIA_DRM_SESSION_H_
#define AVE_MEDIA_DRM_SESSION_H_

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include "base/errors.h"
#include "crypto.h"
#include "media/foundation/drm_info.h"

namespace ave::media {
std::vector<uint8_t> CommonPssh(std::span<const DrmUuid> kids);

struct DrmConfig {
  std::optional<DrmUuid> scheme;
  std::string license_url;
  std::unordered_map<std::string, std::string> license_request_headers;
  bool multi_session = false;
  bool keys_on_demand = false;
  std::vector<uint8_t> offline_key_set_id;
};

struct DrmRequest {
  DrmUuid uuid;
  bool provisioning;
  std::string url;
  std::vector<uint8_t> data;
  std::unordered_map<std::string, std::string> headers;
};

// Runs off the player/decoder loopers. Implementations must bound their I/O.
using DrmCallback =
    std::function<status_t(const DrmRequest&, std::vector<uint8_t>&)>;

class DrmSession {
 public:
  enum class State { kOpening, kOpened, kOpenedWithKeys, kError };
  struct Snapshot {
    State state = State::kOpening;
    std::shared_ptr<Crypto> crypto;
    status_t error = OK;
  };
  Snapshot Get() const;
  // Observers should only post a wakeup, never retain the decoder.
  void Observe(std::function<void()> observer);

 private:
  friend class DrmSessionManager;
  bool Publish(Snapshot snapshot);
  mutable std::mutex mutex_;
  Snapshot snapshot_;
  std::vector<std::function<void()>> observers_;
};

class DrmSessionManager {
 public:
  using SchemeData = DrmInitData::SchemeData;
  using Publish = std::function<bool(DrmSession::Snapshot)>;
  // Safe to call from a platform callback. OK requests keys, expiration
  // requests renewal, other errors terminate the current session.
  using KeyHandler = std::function<void(status_t)>;
  static KeyHandler MakeKeyHandler(std::weak_ptr<Crypto> crypto,
                                   Publish publish,
                                   std::function<status_t(Crypto&)> load);
  using Renewal = std::function<status_t()>;
  static void ScheduleRenewal(std::weak_ptr<Renewal> handle, uint64_t seconds);
  using Backend = std::function<void(const SchemeData&,
                                     const DrmConfig&,
                                     const DrmCallback&,
                                     const Publish&)>;

  DrmSessionManager(DrmConfig config,
                    DrmCallback callback,
                    Backend backend = {});
  std::shared_ptr<DrmSession> AcquireSession(const DrmInitData& init);

 private:
  DrmConfig config_;
  DrmCallback callback_;
  Backend backend_;
  std::vector<std::pair<SchemeData, std::weak_ptr<DrmSession>>> sessions_;
};

}  // namespace ave::media
#endif
