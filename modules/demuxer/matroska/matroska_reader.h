/*
 * matroska_reader.h
 * Copyright (C) 2026 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef DEMUXER_MATROSKA_MATROSKA_READER_H_
#define DEMUXER_MATROSKA_MATROSKA_READER_H_

#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <deque>
#include "base/data_source/data_source.h"
#include "media/foundation/media_frame.h"
#include "media/foundation/media_meta.h"
#include "media/foundation/media_source.h"

// Forward declarations for Ebml/Matroska elements
namespace libebml {
class IOCallback;
class EbmlStream;
class EbmlElement;
}  // namespace libebml

namespace libmatroska {
class KaxSegment;
class KaxInternalBlock;
class KaxCues;
class KaxCluster;
}  // namespace libmatroska

namespace ave {
namespace media {

using ave::base::DataSource;
using ave::media::MediaFrame;
using ave::media::MediaMeta;
using ave::media::MediaSource;
using ave::media::MediaType;

class MatroskaReader {
 public:
  explicit MatroskaReader(std::shared_ptr<DataSource> source);
  ~MatroskaReader();
  status_t Init();
  status_t GetFormat(std::shared_ptr<MediaMeta>& format);
  size_t GetTrackCount();
  status_t GetTrackFormat(std::shared_ptr<MediaMeta>& format, size_t index);
  struct MkvCue {
    uint64_t time_us = 0;
    uint64_t file_pos = 0;
  };

  status_t ReadFrame(size_t track_index,
                     std::shared_ptr<MediaFrame>& frame,
                     const MediaSource::ReadOptions* options);

  const std::vector<MkvCue>& cues() const { return cues_; }
  // Parse a separately fetched cluster range using single-track
  // initialization.
  status_t ReadClusters(std::shared_ptr<DataSource> data,
                        std::deque<std::shared_ptr<MediaFrame>>& frames);

 private:
  std::shared_ptr<DataSource> data_source_;
  struct MkvTrack {
    uint32_t track_num = 0;
    size_t track_index = 0;
    std::shared_ptr<MediaMeta> meta;
    MediaType type = MediaType::UNKNOWN;
    std::list<std::shared_ptr<MediaFrame>> packet_queue;
    uint64_t default_duration_ns = 0;
  };

  status_t ReadNextBlock(uint64_t pgs_scan_end = 0);
  void EnqueueFramesFromBlock(libmatroska::KaxInternalBlock& block,
                              uint64_t duration_scale_units = 0,
                              bool pgs_only = false);
  void ParseCues(libmatroska::KaxCues* cues);
  void LoadSeekCues();
  // Matroska CueRelativePosition is relative to the cluster payload.
  struct SubtitleIndexEntry {
    int64_t start_us, end_us;
    uint64_t cluster, relative;
    uint32_t track;
  };
  void RestoreIndexedSubtitles(uint64_t cluster, int64_t position_us);
  void RestoreUnindexedPgs(uint64_t cluster, int64_t position_us);
  void ResetClusterCursor(uint64_t offset);
  std::vector<SubtitleIndexEntry> subtitle_index_;
  MkvTrack* FindTrackByNumber(uint32_t track_num);

  std::shared_ptr<MediaMeta> source_format_;
  std::vector<MkvTrack> tracks_;
  std::vector<MkvCue> cues_;

  std::unique_ptr<libebml::IOCallback> io_callback_;
  std::unique_ptr<libebml::EbmlStream> stream_;
  libmatroska::KaxSegment* segment_ = nullptr;

  uint64_t timecode_scale_ = 1000000;  // default to 1ms in nanoseconds
  int64_t duration_us_ = -1;
  uint64_t first_cluster_offset_ = 0;
  uint64_t cues_offset_ = 0;

  // Sequential parsing state
  int upper_level_ = 0;
  libebml::EbmlElement* current_element_ = nullptr;
  libmatroska::KaxCluster* current_cluster_ = nullptr;

  std::mutex mutex_;
  const bool en_debug_log_;
};

}  // namespace media
}  // namespace ave

#endif  // DEMUXER_MATROSKA_MATROSKA_READER_H_
