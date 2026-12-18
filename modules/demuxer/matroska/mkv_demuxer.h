/*
 * mkv_demuxer.h
 * Copyright (C) 2026 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef DEMUXER_MATROSKA_MKV_DEMUXER_H_
#define DEMUXER_MATROSKA_MKV_DEMUXER_H_

#include "../demuxer.h"
#include "matroska_reader.h"

namespace ave::media {

struct MkvSource : public MediaSource {
  MkvSource(MatroskaReader* reader,
            size_t track_index,
            std::shared_ptr<MediaMeta> format);
  ~MkvSource() override = default;

  status_t Start(std::shared_ptr<ave::media::Message> params) override;
  status_t Stop() override;
  std::shared_ptr<MediaMeta> GetFormat() override;
  status_t Read(std::shared_ptr<MediaFrame>& frame,
                const ReadOptions* options) override;

 private:
  MatroskaReader* reader_;
  size_t track_index_;
  std::shared_ptr<MediaMeta> format_;
  bool started_ = false;
};

class MkvDemuxer : public Demuxer {
 public:
  explicit MkvDemuxer(std::shared_ptr<DataSource> data_source);
  ~MkvDemuxer() override;

  static std::optional<DemuxerSniffResult> Sniff(
      const std::shared_ptr<DataSource>& data_source);
  static std::vector<std::string> SupportedContainerMimeTypes();

  // Demuxer API
  status_t GetFormat(std::shared_ptr<MediaMeta>& format) override;
  size_t GetTrackCount() override;
  status_t GetTrackFormat(std::shared_ptr<MediaMeta>& format,
                          size_t track_index) override;
  std::shared_ptr<MediaSource> GetTrack(size_t track_index) override;
  const char* name() override;
  bool SeekAffectsAllTracks() const override { return true; }

  // Probes file and parses header elements. Called after construction.
  status_t Init();

 private:
  MatroskaReader reader_;
  std::vector<std::shared_ptr<MediaSource>> sources_;
};
}  // namespace ave::media
#endif
