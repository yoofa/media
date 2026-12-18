#include "drm_session.h"

#include <media/NdkMediaCrypto.h>
#include <media/NdkMediaDrm.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <map>
#include <span>
#include <string_view>
#include "base/android/jni/jni_string.h"
#include "base/android/jni/jvm.h"
#include "base/byte_utils.h"
#include "base/logging.h"
#include "jni_headers/media/android/generated_media_jni/MediaCodecListBridge_jni.h"
#include "media/foundation/media_errors.h"

namespace ave::media {
namespace {
// NDK listeners provide no user context. Each plugin owns one session.
// Check the session ID as well, so stale callbacks cannot target a reused
// handle.
struct Listener {
  std::vector<uint8_t> id;
  DrmSessionManager::KeyHandler handle;
  struct Key {
    status_t status = OK;
    std::chrono::steady_clock::time_point changed =
        std::chrono::steady_clock::now();
  };
  std::map<DrmUuid, Key> keys;
};

std::mutex listener_mutex;
std::unordered_map<AMediaDrm*, Listener>& Listeners() {
  static std::unordered_map<AMediaDrm*, Listener> listeners;
  return listeners;
}

void Dispatch(AMediaDrm* drm, const AMediaDrmSessionId* id, status_t event) {
  std::scoped_lock lock(listener_mutex);
  const auto it = Listeners().find(drm);
  if (it != Listeners().end() && id && id->ptr &&
      std::ranges::equal(it->second.id, std::span(id->ptr, id->length))) {
    it->second.handle(event);
  }
}

void OnEvent(AMediaDrm* drm,
             const AMediaDrmSessionId* id,
             AMediaDrmEventType event,
             int,
             const uint8_t*,
             size_t) {
  switch (event) {
    case EVENT_KEY_REQUIRED:
      Dispatch(drm, id, OK);
      break;
    case EVENT_KEY_EXPIRED:
      Dispatch(drm, id, ERROR_DRM_LICENSE_EXPIRED);
      break;
    case EVENT_SESSION_RECLAIMED:
      Dispatch(drm, id, ERROR_DRM_SESSION_LOST_STATE);
      break;
    case EVENT_PROVISION_REQUIRED:
      Dispatch(drm, id, ERROR_DRM_NOT_PROVISIONED);
      break;
    default:
      break;
  }
}

void OnKeysChange(AMediaDrm* drm,
                  const AMediaDrmSessionId* id,
                  const AMediaDrmKeyStatus* keys,
                  size_t count,
                  bool) {
  if (!keys || !count) {
    return;
  }
  bool identified = false;
  {
    std::scoped_lock lock(listener_mutex);
    const auto it = Listeners().find(drm);
    if (it == Listeners().end() || !id || !id->ptr ||
        !std::ranges::equal(it->second.id, std::span(id->ptr, id->length))) {
      return;
    }
    auto& states = it->second.keys;
    for (const auto& key : std::span(keys, count)) {
      DrmUuid kid{};
      if (!key.keyId.ptr || key.keyId.length != kid.size()) {
        continue;
      }
      std::copy_n(key.keyId.ptr, kid.size(), kid.begin());
      identified = true;
      status_t state = OK;
      switch (key.keyType) {
        case KEY_STATUS_TYPE_USABLE:
          break;
        case KEY_STATUS_TYPE_EXPIRED:
          state = ERROR_DRM_LICENSE_EXPIRED;
          break;
        case KEY_STATUS_TYPE_OUTPUTNOTALLOWED:
          state = ERROR_DRM_INSUFFICIENT_OUTPUT_PROTECTION;
          break;
        case KEY_STATUS_TYPE_STATUSPENDING:
          state = ERROR_RETRY;
          break;
        default:
          state = ERROR_DRM_UNKNOWN;
          break;
      }
      if (states.size() >= 4096 && !states.contains(kid)) {
        states.clear();
      }
      const auto previous = states.find(kid);
      if (previous == states.end() || previous->second.status != state) {
        states[kid] = {.status = state};
        AVE_LOG(LS_INFO) << "[DRM] key status changed status="
                         << (state == OK            ? "USABLE"
                             : state == ERROR_RETRY ? "PENDING"
                                                    : StrCryptoError(state))
                         << " tracked=" << states.size();
      }
    }
  }
  // A callback may describe only the changed keys. A restriction on an
  // unused key must not interrupt playback of another key.
  if (identified) {
    return;
  }
  const auto statuses = std::span(keys, count);
  if (std::ranges::all_of(statuses, [](const auto& key) {
        return key.keyType == KEY_STATUS_TYPE_EXPIRED;
      })) {
    Dispatch(drm, id, ERROR_DRM_LICENSE_EXPIRED);
  } else if (std::ranges::all_of(statuses, [](const auto& key) {
               return key.keyType == KEY_STATUS_TYPE_OUTPUTNOTALLOWED;
             })) {
    Dispatch(drm, id, ERROR_DRM_INSUFFICIENT_OUTPUT_PROTECTION);
  }
}

class AndroidCrypto final : public Crypto,
                            public std::enable_shared_from_this<AndroidCrypto> {
 public:
  explicit AndroidCrypto(DrmUuid uuid)
      : uuid_(uuid), drm_(AMediaDrm_createByUUID(uuid.data())) {}
  ~AndroidCrypto() override {
    {
      std::scoped_lock lock(listener_mutex);
      Listeners().erase(drm_);
    }
    if (crypto_) {
      AMediaCrypto_delete(crypto_);
    }
    if (id_.ptr) {
      AMediaDrm_closeSession(drm_, &id_);
      AVE_LOG(LS_INFO) << "[DRM] session closed";
    }
    if (drm_) {
      AMediaDrm_release(drm_);
    }
  }
  AMediaCrypto* GetMediaCrypto() const override { return crypto_; }
  bool RequiresSecureDecoder(const std::string& mime) const override {
    // The NDK query takes no session and cannot distinguish Widevine L1/L3.
    if (!ave::jni::GetJVM()) {
      return mime.starts_with("video/") && uuid_ != kClearKeyUuid;
    }
    return jni::Java_MediaCodecListBridge_requiresSecureDecoder(
        ave::jni::AttachCurrentThreadIfNeeded(),
        std::vector<uint8_t>(uuid_.begin(), uuid_.end()),
        std::vector<uint8_t>(id_.ptr, id_.ptr + id_.length), mime);
  }
  status_t Open(const DrmCallback& callback) {
    if (!drm_) {
      return ERROR_DRM_CANNOT_HANDLE;
    }
    auto status = AMediaDrm_openSession(drm_, &id_);
    if (status == AMEDIA_DRM_NOT_PROVISIONED) {
      AVE_LOG(LS_INFO) << "[DRM] device provisioning required";
      const uint8_t* bytes = nullptr;
      // AOSP checks *provisionRequestSize before replacing it with the
      // actual length of the framework-owned request.
      size_t size = 1;
      const char* url = nullptr;
      status = AMediaDrm_getProvisionRequest(drm_, &bytes, &size, &url);
      if (status != AMEDIA_OK || !bytes || !size || !url || !*url) {
        AVE_LOG(LS_ERROR) << "[DRM] getProvisionRequest failed status="
                          << status;
        return ERROR_DRM_PROVISIONING_CONFIG;
      }
      std::vector<uint8_t> response;
      const auto err = callback({.uuid = uuid_,
                                 .provisioning = true,
                                 .url = url,
                                 .data = {bytes, bytes + size},
                                 .headers = {}},
                                response);
      if (err != OK || response.empty()) {
        AVE_LOG(LS_ERROR) << "[DRM] provisioning callback failed error=" << err;
        return ERROR_DRM_PROVISIONING_REQUEST_REJECTED;
      }
      status = AMediaDrm_provideProvisionResponse(drm_, response.data(),
                                                  response.size());
      if (status != AMEDIA_OK) {
        AVE_LOG(LS_ERROR) << "[DRM] provideProvisionResponse failed status="
                          << status;
        return ERROR_DRM_PROVISIONING_CERTIFICATE;
      }
      status = AMediaDrm_openSession(drm_, &id_);
    }
    if (status != AMEDIA_OK || !id_.ptr || !id_.length) {
      AVE_LOG(LS_ERROR) << "[DRM] openSession failed status=" << status;
      if (status == AMEDIA_DRM_RESOURCE_BUSY) {
        return ERROR_DRM_RESOURCE_BUSY;
      }
      return status == AMEDIA_DRM_NOT_PROVISIONED
                 ? ERROR_DRM_NOT_PROVISIONED
                 : ERROR_DRM_SESSION_NOT_OPENED;
    }
    AVE_LOG(LS_INFO) << "[DRM] session opened scheme="
                     << (uuid_ == kWidevineUuid ? "Widevine" : "ClearKey");
    crypto_ = AMediaCrypto_new(uuid_.data(), id_.ptr, id_.length);
    return crypto_ ? status_t{OK} : ERROR_DRM_DECRYPT_UNIT_NOT_INITIALIZED;
  }
  status_t EnsureKey(const CryptoInfo& sample,
                     const std::shared_ptr<const DrmInitData>& drm,
                     bool rejected) override {
    std::scoped_lock lock(listener_mutex);
    const auto it = Listeners().find(drm_);
    if (it == Listeners().end()) {
      return ERROR_DRM_SESSION_NOT_OPENED;
    }
    auto& keys = it->second.keys;
    const auto state = keys.find(sample.kid);
    if (!rejected) {
      if (state != keys.end() &&
          state->second.status != ERROR_DRM_LICENSE_EXPIRED) {
        if (state->second.status == ERROR_RETRY &&
            std::chrono::steady_clock::now() - state->second.changed >
                std::chrono::seconds(5)) {
          return ERROR_DRM_KEY_NOT_LOADED;
        }
        return state->second.status;
      }
      if (state == keys.end() && !on_demand_) {
        return OK;
      }
    }
    if (offline_) {
      return ERROR_DRM_NO_LICENSE;
    }
    if (!pending_) {
      if (keys.size() >= 4096 && !keys.contains(sample.kid)) {
        keys.clear();
      }
      pending_ = sample.kid;
      pending_init_ = drm;
      keys[sample.kid] = {.status = ERROR_DRM_LICENSE_EXPIRED};
    }
    // A previous request may have been completing when this KID arrived.
    // The handler coalesces duplicates until its worker becomes idle.
    it->second.handle(OK);
    return WOULD_BLOCK;
  }

  status_t Restore(const std::vector<uint8_t>& id) {
    const AMediaDrmKeySetId keys{.ptr = id.data(), .length = id.size()};
    return AMediaDrm_restoreKeys(drm_, &id_, &keys) == AMEDIA_OK
               ? status_t{OK}
               : ERROR_DRM_NO_LICENSE;
  }

  status_t Listen(const DrmSessionManager::KeyHandler& handle,
                  const DrmConfig& config) {
    offline_ = !config.offline_key_set_id.empty();
    on_demand_ = config.keys_on_demand && !offline_;
    {
      std::scoped_lock lock(listener_mutex);
      Listeners().emplace(drm_, Listener{.id = {id_.ptr, id_.ptr + id_.length},
                                         .handle = handle});
    }
    if (AMediaDrm_setOnEventListener(drm_, OnEvent) != AMEDIA_OK) {
      return ERROR_DRM_MEDIA_FRAMEWORK;
    }
    if (__builtin_available(android 29, *)) {
      if (AMediaDrm_setOnKeysChangeListener(drm_, OnKeysChange) != AMEDIA_OK) {
        AVE_LOG(LS_WARNING) << "[DRM] key status notifications unavailable";
      }
    }
    return OK;
  }
  status_t Load(const DrmInitData::SchemeData& scheme,
                const DrmConfig& config,
                const DrmCallback& callback,
                bool proactive = false) {
    const auto start = std::chrono::steady_clock::now();
    const uint8_t* bytes = nullptr;
    size_t size = 0;
    const char* url = nullptr;
    std::span<const uint8_t> init = scheme.data;
    std::vector<uint8_t> common;
    std::shared_ptr<const DrmInitData> segment;
    std::optional<DrmUuid> kid;
    if (!proactive) {
      std::scoped_lock lock(listener_mutex);
      kid = pending_;
      segment = std::move(pending_init_);
    }
    if (kid && on_demand_) {
      if (uuid_ == kClearKeyUuid) {
        common = CommonPssh(std::span(&*kid, 1));
        init = common;
      } else if (segment && scheme.mime == "video/mp4") {
        // Prefer a matching version-1 box, or the latest segment PSSH
        // for version-0 boxes with opaque vendor data.
        for (const auto& entry : segment->schemes) {
          if (entry.uuid != uuid_ || entry.data.size() < 32) {
            continue;
          }
          const size_t header = base::U32_AT(entry.data.data()) == 1 ? 16 : 8;
          if (entry.data[header] == 0) {
            init = entry.data;
            continue;
          }
          if (entry.data.size() < header + 28) {
            continue;
          }
          const auto count = base::U32_AT(entry.data.data() + header + 20);
          auto ids = std::span(entry.data).subspan(header + 24);
          for (uint32_t i = 0; i < count && ids.size() >= 16; ++i) {
            if (std::ranges::equal(ids.first(16), *kid)) {
              init = entry.data;
              break;
            }
            ids = ids.subspan(16);
          }
          if (init.data() == entry.data.data()) {
            break;
          }
        }
      }
    }
    media_status_t status = AMEDIA_OK;
    if (__builtin_available(android 33, *)) {
      status = AMediaDrm_getKeyRequestWithDefaultUrlAndType(
          drm_, &id_, init.data(), init.size(), scheme.mime.c_str(),
          KEY_TYPE_STREAMING, nullptr, 0, &bytes, &size, &url, nullptr);
    } else {
      status = AMediaDrm_getKeyRequest(drm_, &id_, init.data(), init.size(),
                                       scheme.mime.c_str(), KEY_TYPE_STREAMING,
                                       nullptr, 0, &bytes, &size);
    }
    if (status == AMEDIA_DRM_NOT_PROVISIONED) {
      return ERROR_DRM_NOT_PROVISIONED;
    }
    if (status != AMEDIA_OK || !bytes || !size) {
      return ERROR_DRM_INIT_DATA;
    }
    std::vector<uint8_t> response;
    // Never forward application credentials to a URL supplied by media.
    if (config.license_url.empty() && !config.license_request_headers.empty()) {
      return ERROR_DRM_LICENSE_REQUEST_REJECTED;
    }
    const auto err = callback(
        {.uuid = uuid_,
         .provisioning = false,
         .url = config.license_url.empty() && url ? url : config.license_url,
         .data = {bytes, bytes + size},
         .headers = config.license_request_headers},
        response);
    if (err != OK) {
      return err;
    }
    if (kid) {
      std::scoped_lock lock(listener_mutex);
      auto& states = Listeners().at(drm_).keys;
      const auto previous = states.find(*kid);
      if (previous != states.end() &&
          previous->second.status == ERROR_DRM_LICENSE_EXPIRED) {
        states.erase(previous);
      }
    }
    AMediaDrmKeySetId keys{};
    if (AMediaDrm_provideKeyResponse(drm_, &id_, response.data(),
                                     response.size(), &keys) != AMEDIA_OK) {
      return ERROR_DRM_NO_LICENSE;
    }
    if (kid) {
      std::scoped_lock lock(listener_mutex);
      auto& states = Listeners().at(drm_).keys;
      // Some plugins omit per-KID callbacks. Do not overwrite an explicit
      // restriction delivered synchronously by provideKeyResponse.
      const auto result = states.try_emplace(*kid);
      pending_.reset();
      if (result.first->second.status != OK &&
          result.first->second.status != ERROR_RETRY) {
        return result.first->second.status;
      }
    }
    AVE_LOG(LS_INFO) << "[DRM] " << (proactive ? "renewed" : "keys loaded")
                     << " scheme="
                     << (uuid_ == kWidevineUuid ? "Widevine" : "ClearKey")
                     << " mime=" << scheme.mime << " elapsed_ms="
                     << std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - start)
                            .count();
    ScheduleRenewal(scheme, config, callback);
    return OK;
  }

 private:
  void ScheduleRenewal(const DrmInitData::SchemeData& scheme,
                       const DrmConfig& config,
                       const DrmCallback& callback) {
    renewal_.reset();
    std::array<AMediaDrmKeyValue, 32> values{};
    size_t count = values.size();
    if (AMediaDrm_queryKeyStatus(drm_, &id_, values.data(), &count) !=
            AMEDIA_OK ||
        count > values.size()) {
      return;
    }
    uint64_t remaining = UINT64_MAX;
    for (const auto& pair : std::span(values).first(count)) {
      if (!pair.mKey || !pair.mValue) {
        continue;
      }
      const std::string_view name(pair.mKey);
      if (name != "LicenseDurationRemaining" &&
          name != "PlaybackDurationRemaining") {
        continue;
      }
      const std::string_view value(pair.mValue);
      uint64_t seconds = 0;
      const auto result =
          std::from_chars(value.data(), value.data() + value.size(), seconds);
      if (result.ec == std::errc{} &&
          result.ptr == value.data() + value.size()) {
        remaining = std::min(remaining, seconds);
      }
    }
    if (remaining != UINT64_MAX) {
      renewal_ = std::make_shared<DrmSessionManager::Renewal>(
          [weak = weak_from_this(), scheme, config, callback]() -> status_t {
            auto self = weak.lock();
            if (!self) {
              return DEAD_OBJECT;
            }
            auto result = self->Load(scheme, config, callback, true);
            if (result != OK) {
              AVE_LOG(LS_WARNING)
                  << "[DRM] background renewal failed status=" << result;
            }
            return result;
          });
      DrmSessionManager::ScheduleRenewal(renewal_, remaining);
    }
  }

  std::shared_ptr<DrmSessionManager::Renewal> renewal_;
  bool on_demand_ = false;
  bool offline_ = false;
  std::optional<DrmUuid> pending_;
  std::shared_ptr<const DrmInitData> pending_init_;
  DrmUuid uuid_;
  AMediaDrm* drm_;
  AMediaDrmSessionId id_{};
  AMediaCrypto* crypto_ = nullptr;
};
}  // namespace

void OpenAndroidSession(const DrmSessionManager::SchemeData& data,
                        const DrmConfig& config,
                        const DrmCallback& callback,
                        const DrmSessionManager::Publish& publish) {
  auto crypto = std::make_shared<AndroidCrypto>(data.uuid);
  auto err = crypto->Open(callback);
  if (err == OK) {
    const bool offline = !config.offline_key_set_id.empty();
    auto handle = DrmSessionManager::MakeKeyHandler(
        crypto, publish, [data, config, callback](Crypto& current) {
          if (!config.offline_key_set_id.empty()) {
            return static_cast<status_t>(ERROR_DRM_LICENSE_EXPIRED);
          }
          const auto status =
              static_cast<AndroidCrypto&>(current).Load(data, config, callback);
          if (status != OK) {
            AVE_LOG(LS_ERROR) << "[DRM] key request failed error=" << status;
          }
          return status;
        });
    err = crypto->Listen(handle, config);
    if (err == OK && offline) {
      err = crypto->Restore(config.offline_key_set_id);
    }
    if (err == OK && (offline || config.keys_on_demand)) {
      publish({.state = DrmSession::State::kOpenedWithKeys, .crypto = crypto});
      return;
    }
    if (err == OK &&
        publish({.state = DrmSession::State::kOpened, .crypto = crypto})) {
      handle(OK);
      return;
    }
  }
  if (err != OK) {
    AVE_LOG(LS_ERROR) << "[DRM] session failed mime=" << data.mime
                      << " error=" << err;
    publish(
        {.state = DrmSession::State::kError, .crypto = crypto, .error = err});
  }
}
}  // namespace ave::media
