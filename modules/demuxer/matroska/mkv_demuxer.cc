/*
 * mkv_demuxer.cc
 * Copyright (C) 2026 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "mkv_demuxer.h"

#include <array>
#include "media/foundation/media_mimes.h"
namespace ave::media {
// ========== MkvSource ==========

MkvSource::MkvSource(MatroskaReader* reader,
                     size_t track_index,
                     std::shared_ptr<MediaMeta> format)
    : reader_(reader), track_index_(track_index), format_(std::move(format)) {}

status_t MkvSource::Start(std::shared_ptr<ave::media::Message> /*params*/) {
  started_ = true;
  return OK;
}

status_t MkvSource::Stop() {
  started_ = false;
  return OK;
}

std::shared_ptr<MediaMeta> MkvSource::GetFormat() {
  return format_;
}

status_t MkvSource::Read(std::shared_ptr<MediaFrame>& frame,
                         const ReadOptions* options) {
  if (!started_) {
    return NO_INIT;
  }
  return reader_->ReadFrame(track_index_, frame, options);
}

// ========== MkvDemuxer ==========

MkvDemuxer::MkvDemuxer(std::shared_ptr<DataSource> data)
    : Demuxer(data), reader_(std::move(data)) {}
MkvDemuxer::~MkvDemuxer() = default;
std::optional<DemuxerSniffResult> MkvDemuxer::Sniff(
    const std::shared_ptr<DataSource>& data_source) {
  constexpr size_t kProbeSize = 4096;
  std::array<uint8_t, kProbeSize> probe = {};
  if (!data_source || data_source->ReadAt(0, probe.data(), probe.size()) < 4) {
    return std::nullopt;
  }
  if (probe[0] != 0x1a || probe[1] != 0x45 || probe[2] != 0xdf ||
      probe[3] != 0xa3) {
    return std::nullopt;
  }

  const std::string_view header(reinterpret_cast<const char*>(probe.data()),
                                probe.size());
  if (header.find("webm") != std::string_view::npos) {
    return DemuxerSniffResult{"video/webm"};
  }
  if (header.find("matroska") != std::string_view::npos) {
    return DemuxerSniffResult{media::MEDIA_MIMETYPE_CONTAINER_MATROSKA};
  }
  return std::nullopt;
}

std::vector<std::string> MkvDemuxer::SupportedContainerMimeTypes() {
  return {media::MEDIA_MIMETYPE_CONTAINER_MATROSKA, "audio/x-matroska",
          "video/webm", "audio/webm"};
}

const char* MkvDemuxer::name() {
  return "MkvDemuxer";
}

status_t MkvDemuxer::Init() {
  auto err = reader_.Init();
  if (err != OK) {
    return err;
  }
  for (size_t i = 0; i < reader_.GetTrackCount(); ++i) {
    std::shared_ptr<MediaMeta> format;
    reader_.GetTrackFormat(format, i);
    sources_.push_back(std::make_shared<MkvSource>(&reader_, i, format));
  }
  return OK;
}
status_t MkvDemuxer::GetFormat(std::shared_ptr<MediaMeta>& format) {
  return reader_.GetFormat(format);
}
size_t MkvDemuxer::GetTrackCount() {
  return reader_.GetTrackCount();
}
status_t MkvDemuxer::GetTrackFormat(std::shared_ptr<MediaMeta>& format,
                                    size_t index) {
  return reader_.GetTrackFormat(format, index);
}
std::shared_ptr<MediaSource> MkvDemuxer::GetTrack(size_t track_index) {
  if (track_index >= sources_.size()) {
    return nullptr;
  }
  return sources_[track_index];
}

}  // namespace ave::media
