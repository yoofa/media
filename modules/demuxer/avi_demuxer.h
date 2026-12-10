#ifndef MEDIA_MODULES_DEMUXER_AVI_DEMUXER_H_
#define MEDIA_MODULES_DEMUXER_AVI_DEMUXER_H_

#include "demuxer.h"

namespace ave::media {

class AviDemuxer : public Demuxer {
 public:
  explicit AviDemuxer(std::shared_ptr<DataSource> source);
  ~AviDemuxer() override;

  static std::optional<DemuxerSniffResult> Sniff(
      const std::shared_ptr<DataSource>& source);
  static std::vector<std::string> SupportedContainerMimeTypes();
  status_t Init();
  const char* name() override;
  status_t GetFormat(std::shared_ptr<MediaMeta>& format) override;
  size_t GetTrackCount() override;
  status_t GetTrackFormat(std::shared_ptr<MediaMeta>& format,
                          size_t index) override;
  std::shared_ptr<MediaSource> GetTrack(size_t index) override;

 private:
  class Track;
  std::shared_ptr<MediaMeta> format_;
  std::vector<std::shared_ptr<Track>> tracks_;
};

}  // namespace ave::media
#endif
