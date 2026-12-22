/*
 * audio_track.h
 * Copyright (C) 2024 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef AUDIO_TRACK_H
#define AUDIO_TRACK_H

#include <functional>
#include <optional>

#include "audio.h"
#include "base/errors.h"
#include "base/types.h"

namespace ave {
namespace media {
class AudioTrack {
 public:
  enum cb_event_t {
    CB_EVENT_FILL_BUFFER,  // Request to write more data to buffer.
    CB_EVENT_STREAM_END,   // Sent after all the buffers queued in AF and HW are
                           // played back (after stop is called)
    CB_EVENT_TEAR_DOWN     // The AudioTrack was invalidated due to use case
                           // change: Need to re-evaluate offloading options
  };

  using AudioCallback = std::function<void(AudioTrack* audio_track,
                                           void* buffer,
                                           size_t size,
                                           void* cookie,
                                           cb_event_t event)>;

  virtual ~AudioTrack() = default;

  virtual bool ready() const = 0;  // audio output is open and ready
  virtual ssize_t bufferSize() const = 0;
  virtual ssize_t frameCount() const = 0;
  virtual ssize_t channelCount() const = 0;
  virtual ssize_t frameSize() const = 0;
  virtual uint32_t sampleRate() const = 0;
  virtual uint32_t latency() const = 0;
  virtual float msecsPerFrame() const = 0;

  // Returns the best available observation closest to audio presentation.
  // framePosition <-> timeNs is one observation, in frames and CLOCK_MONOTONIC
  // nanoseconds. Quality can change and observations may move backward.
  // Open, Stop and Flush begin a new epoch; Pause/Start preserve the epoch.
  // Returns OK only for a valid observation with a known quality. Unavailable
  // observations return an error and leave *ts unchanged.
  // Lifecycle operations must be serialized with timestamp queries and writes.
  virtual status_t GetTimestamp(AudioTimestamp* ts) const = 0;
  virtual int64_t GetBufferDurationInUs() const = 0;

  // if cb is nullptr, use write() to fill the buffer
  virtual status_t Open(audio_config_t config,
                        AudioCallback cb,
                        void* cookie) = 0;

  status_t Open(audio_config_t config) {
    return Open(config, nullptr, nullptr);
  }

  /* Input parameter |size| is in byte units stored in |buffer|.
   * Data is copied over and actual number of bytes written (>= 0)
   * is returned, or no data is copied and a negative status code
   * is returned (even when |blocking| is true).
   * When |blocking| is false, Write returns immediately after
   * part of or full |buffer| is copied over.
   * When |blocking| is true, Write waits to copy the entire
   * buffer, unless an error occurs or the copy operation is
   * prematurely stopped.
   */
  // pts_ns is a media presentation timestamp for hardware A/V sync.
  // Backends without timed writes return INVALID_OPERATION when it is present.
  virtual ssize_t Write(const void* buffer,
                        size_t size,
                        bool blocking,
                        std::optional<int64_t> pts_ns) = 0;

  ssize_t Write(const void* buffer, size_t size, bool blocking = true) {
    return Write(buffer, size, blocking, std::nullopt);
  }

  // Pitch-preserving speed multiplier. On failure leave the old rate active.
  virtual status_t SetPlaybackRate(float rate) {
    return rate == 1.0f ? OK : INVALID_OPERATION;
  }

  virtual status_t Start() = 0;
  virtual void Stop() = 0;
  virtual void Flush() = 0;
  virtual void Pause() = 0;
  virtual void Close() = 0;
};
}  // namespace media
}  // namespace ave

#endif /* !AUDIO_TRACK_H */
