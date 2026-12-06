/*
 * ffmpeg_demuxer_factory.h
 * Copyright (C) 2022 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef FFMPEG_DEMUXER_FACTORY_H
#define FFMPEG_DEMUXER_FACTORY_H

#include <memory>

#include "../demuxer.h"
#include "../demuxer_factory.h"
#include "base/data_source/data_source.h"

namespace ave {
namespace media {

using ave::base::DataSource;

class FFmpegDemuxerFactory : public DemuxerFactory {
 public:
  FFmpegDemuxerFactory() = default;
  ~FFmpegDemuxerFactory() override = default;

  std::shared_ptr<Demuxer> CreateDemuxer(
      std::shared_ptr<DataSource> data_source) override;
  std::shared_ptr<Demuxer> CreateDemuxer(
      std::shared_ptr<DataSource> data_source,
      const std::vector<std::string>& preferred_container_mime_types) override;
};

}  // namespace media
}  // namespace ave

#endif /* !FFMPEG_DEMUXER_FACTORY_H */
