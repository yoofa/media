/*
 * alsa_audio_track.h
 * Copyright (C) 2024 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef AVE_MEDIA_AUDIO_LINUX_ALSA_AUDIO_TRACK_H_
#define AVE_MEDIA_AUDIO_LINUX_ALSA_AUDIO_TRACK_H_

#include <alsa/asoundlib.h>
#include <sys/ioctl.h>
#include <sys/soundcard.h>
#include <vector>

#include <atomic>
#include <memory>
#include <mutex>

#include "base/task_util/repeating_task.h"
#include "base/task_util/task_runner.h"
#include "base/types.h"
#include "media/audio/audio.h"
#include "media/audio/audio_track.h"
#include "media/audio/linux/alsa_audio_device.h"
#include "media/audio/linux/alsa_symbol_table.h"

namespace ave {
namespace media {
namespace linux_audio {

class AlsaAudioTrack : public AudioTrack {
 public:
  explicit AlsaAudioTrack(AlsaSymbolTable* symbol_table);
  ~AlsaAudioTrack() override;

  // AudioTrack implementation
  bool ready() const override;
  ssize_t bufferSize() const override;
  ssize_t frameCount() const override;
  ssize_t channelCount() const override;
  ssize_t frameSize() const override;
  uint32_t sampleRate() const override;
  uint32_t latency() const override;
  float msecsPerFrame() const override;

  status_t GetTimestamp(AudioTimestamp* ts) const override;
  int64_t GetBufferDurationInUs() const override;

  status_t Open(audio_config_t config, AudioCallback cb, void* cookie) override;
  using AudioTrack::Write;
  ssize_t Write(const void* buffer,
                size_t size,
                bool blocking,
                std::optional<int64_t> pts_ns) override;
  status_t Start() override;
  void Stop() override;
  void Flush() override;
  void Pause() override;
  void Close() override;

 private:
  status_t SetHWParams();
  status_t SetSWParams();
  status_t RecoverIfNeeded(int error);
  uint64_t CallbackThreadFunc();

  AlsaSymbolTable* symbol_table_;
  snd_pcm_t* handle_;
  audio_config_t config_;
  AudioCallback callback_;
  void* cookie_;

  bool ready_;
  bool playing_;
  mutable std::mutex position_mutex_;
  int64_t frames_written_ = 0;

  snd_pcm_uframes_t period_size_;
  snd_pcm_uframes_t buffer_size_;

  // Callback mode support
  std::vector<uint8_t> callback_buffer_;
  std::unique_ptr<base::TaskRunner> task_runner_;
  base::RepeatingTaskHandle repeating_task_;
  std::atomic<bool> callback_running_;
};

}  // namespace linux_audio
}  // namespace media
}  // namespace ave

#endif  // AVE_MEDIA_AUDIO_LINUX_ALSA_AUDIO_TRACK_H_
