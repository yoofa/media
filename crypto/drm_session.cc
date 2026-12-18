#include "drm_session.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <span>
#include <utility>
#include "base/task_util/default_task_runner_factory.h"
#include "base/task_util/task_runner.h"
#include "media/foundation/media_errors.h"
#ifdef __ANDROID__
#include <media/NdkMediaCrypto.h>
#endif

namespace ave::media {
#ifdef __ANDROID__
void OpenAndroidSession(const DrmSessionManager::SchemeData&,
                        const DrmConfig&,
                        const DrmCallback&,
                        const DrmSessionManager::Publish&);
#endif

namespace {
base::TaskRunner& DrmWorker() {
  // Keep renewals on the opening worker. One slow request should not
  // block the next session, and player teardown must never join a worker.
  static base::TaskRunner first(
      base::CreateDefaultTaskRunnerFactory()->CreateTaskRunner(
          "MediaDrm1", base::TaskRunnerFactory::Priority::NORMAL));
  static base::TaskRunner second(
      base::CreateDefaultTaskRunnerFactory()->CreateTaskRunner(
          "MediaDrm2", base::TaskRunnerFactory::Priority::NORMAL));
  if (first.IsCurrent()) {
    return first;
  }
  if (second.IsCurrent()) {
    return second;
  }
  static std::atomic_uint next{0};
  return next.fetch_add(1) % 2 == 0 ? first : second;
}
}  // namespace

DrmSessionManager::KeyHandler DrmSessionManager::MakeKeyHandler(
    std::weak_ptr<Crypto> crypto,
    Publish publish,
    std::function<status_t(Crypto&)> load) {
  // A CDM may emit both KEY_REQUIRED and an expired key status for one
  // renewal. Coalesce on the callback thread, before posting to the worker.
  enum class Request { kIdle, kLoading, kClosed };
  auto pending = std::make_shared<std::atomic<Request>>(Request::kIdle);
  return [crypto, &worker = DrmWorker(), publish = std::move(publish),
          load = std::move(load), pending](status_t event) {
    const bool request = event == OK || event == ERROR_DRM_LICENSE_EXPIRED;
    if (request) {
      auto expected = Request::kIdle;
      if (!pending->compare_exchange_strong(expected, Request::kLoading)) {
        return;
      }
    } else if (pending->exchange(Request::kClosed) == Request::kClosed) {
      return;
    }
    worker.PostTask([crypto, publish, load, pending, event, request] {
      auto current = crypto.lock();
      if (!current || (request && pending->load() == Request::kClosed)) {
        return;
      }
      auto result = event;
      if (request) {
        // Keep the existing codec and hold encrypted input until keys return.
        if (!publish(
                {.state = DrmSession::State::kOpened, .crypto = current})) {
          return;
        }
        result = load(*current);
        // A reclaimed session wins over a response that was in flight.
        auto expected = Request::kLoading;
        if (!pending->compare_exchange_strong(expected, Request::kIdle)) {
          return;
        }
      }
      publish({.state = result == OK ? DrmSession::State::kOpenedWithKeys
                                     : DrmSession::State::kError,
               .crypto = current,
               .error = result});
    });
  };
}

namespace {
// Run on the opening worker, serialized with foreground key requests. Only
// a missing/expired key may stall input. An early refresh is best effort.
void PostRenewal(std::weak_ptr<DrmSessionManager::Renewal> handle,
                 uint64_t delay,
                 std::chrono::steady_clock::time_point expiry,
                 uint64_t backoff) {
  DrmWorker().PostDelayedTask(
      [handle, expiry, backoff] {
        auto renew = handle.lock();
        if (!renew || std::chrono::steady_clock::now() >= expiry) {
          return;
        }
        const auto result = (*renew)();
        if (result != OK && result != DEAD_OBJECT && backoff <= 4 &&
            std::chrono::steady_clock::now() + std::chrono::seconds(backoff) <
                expiry) {
          PostRenewal(handle, backoff, expiry, backoff * 2);
        }
      },
      delay * 1000000);
}
}  // namespace

void DrmSessionManager::ScheduleRenewal(std::weak_ptr<Renewal> handle,
                                        uint64_t seconds) {
  if (seconds < 2 || seconds > 315360000) {
    return;
  }
  const auto lead = std::min<uint64_t>(60, seconds / 2);
  PostRenewal(handle, seconds - lead,
              std::chrono::steady_clock::now() + std::chrono::seconds(seconds),
              1);
}

DrmSession::Snapshot DrmSession::Get() const {
  std::scoped_lock lock(mutex_);
  return snapshot_;
}

void DrmSession::Observe(std::function<void()> observer) {
  std::scoped_lock lock(mutex_);
  if (snapshot_.state != State::kError) {
    observers_.push_back(std::move(observer));
  }
}

bool DrmSession::Publish(Snapshot snapshot) {
  std::vector<std::function<void()>> observers;
  {
    std::scoped_lock lock(mutex_);
    if (snapshot_.state == State::kError) {
      return false;
    }
    if (snapshot_.state == snapshot.state &&
        snapshot_.crypto == snapshot.crypto) {
      return true;
    }
    snapshot_ = std::move(snapshot);
    if (snapshot_.state != State::kError) {
      observers = observers_;
    } else {
      observers.swap(observers_);
    }
  }
  for (const auto& observer : observers) {
    observer();
  }
  return true;
}

DrmSessionManager::DrmSessionManager(DrmConfig config,
                                     DrmCallback callback,
                                     Backend backend)
    : config_(std::move(config)),
      callback_(std::move(callback)),
      backend_(std::move(backend)) {
#ifdef __ANDROID__
  if (!backend_) {
    backend_ = OpenAndroidSession;
  }
#endif
}

std::vector<uint8_t> CommonPssh(std::span<const DrmUuid> kids) {
  if (kids.empty() || kids.size() > 4096) {
    return {};
  }
  std::vector<uint8_t> pssh;
  pssh.reserve(36 + 16 * kids.size());
  const auto append32 = [&pssh](size_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
      pssh.push_back(static_cast<uint8_t>(value >> shift));
    }
  };
  append32(36 + 16 * kids.size());
  pssh.insert(pssh.end(), {'p', 's', 's', 'h', 1, 0, 0, 0});
  pssh.insert(pssh.end(), kCommonPsshUuid.begin(), kCommonPsshUuid.end());
  append32(kids.size());
  for (const auto& kid : kids) {
    pssh.insert(pssh.end(), kid.begin(), kid.end());
  }
  append32(0);
  return pssh;
}

// Called on the player looper. A manager never spans two media resources.
std::shared_ptr<DrmSession> DrmSessionManager::AcquireSession(
    const DrmInitData& init) {
  SchemeData selected;
  for (const auto& scheme : init.schemes) {
    auto uuid = scheme.uuid == kCommonPsshUuid ? kClearKeyUuid : scheme.uuid;
    if (config_.scheme && uuid != *config_.scheme) {
      continue;
    }
    if (uuid != kWidevineUuid && uuid != kClearKeyUuid) {
      continue;
    }
#ifdef __ANDROID__
    // A common PSSH may accompany a vendor PSSH on devices without that CDM.
    if (!config_.scheme && init.schemes.size() > 1 &&
        !AMediaCrypto_isCryptoSchemeSupported(uuid.data())) {
      continue;
    }
#endif
    if (selected.uuid == kWidevineUuid) {
      // Compatible Widevine PSSH boxes can be submitted together. WebM
      // uses a raw KID instead and must retain the original bytes.
      if (uuid == kWidevineUuid && selected.mime == "video/mp4" &&
          selected.mime == scheme.mime) {
        selected.data.insert(selected.data.end(), scheme.data.begin(),
                             scheme.data.end());
      }
      continue;
    }
    selected = scheme;
    selected.uuid = uuid;
  }
  const bool explicit_clear =
      config_.scheme == kClearKeyUuid && init.schemes.empty();
  if (explicit_clear ||
      (selected.uuid == kClearKeyUuid && !init.key_ids.empty())) {
    // Android ClearKey expects a single version-1 common PSSH.
    const auto kids = init.key_ids.empty() ? std::span(&init.default_kid, 1)
                                           : std::span(init.key_ids);
    selected.uuid = kClearKeyUuid;
    selected.data = CommonPssh(kids);
  }
  if (!backend_ || (!callback_ && config_.offline_key_set_id.empty()) ||
      selected.data.empty()) {
    return nullptr;
  }
  std::erase_if(sessions_,
                [](const auto& entry) { return entry.second.expired(); });
  for (const auto& [data, weak] : sessions_) {
    if (data.uuid == selected.uuid &&
        (!config_.multi_session || data == selected)) {
      if (auto session = weak.lock();
          session && session->Get().state != DrmSession::State::kError) {
        return session;
      }
    }
  }
  auto session = std::make_shared<DrmSession>();
  sessions_.emplace_back(selected, session);
  // Network work never holds a player, codec or session alive. Reset drops
  // the last consumer without joining a blocked license request.
  DrmWorker().PostTask([weak = std::weak_ptr(session), backend = backend_,
                        config = config_, callback = callback_,
                        data = std::move(selected)] {
    if (weak.expired()) {
      return;
    }
    const auto request = [weak, callback](
                             const DrmRequest& input,
                             std::vector<uint8_t>& output) -> status_t {
      if (weak.expired() || !callback) {
        return DEAD_OBJECT;
      }
      auto result = callback(input, output);
      return weak.expired() ? status_t{DEAD_OBJECT} : result;
    };
    backend(data, config, request, [weak](DrmSession::Snapshot snapshot) {
      auto current = weak.lock();
      return current && current->Publish(std::move(snapshot));
    });
  });
  return session;
}
}  // namespace ave::media
