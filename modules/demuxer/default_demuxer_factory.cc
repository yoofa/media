/*
 * default_demuxer_factory.cc
 * Copyright (C) 2024 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "default_demuxer_factory.h"

#include "base/logging.h"
#include "internal_demuxer_factory.h"

#ifdef AVE_FFMPEG_DEMUXER
#include "ffmpeg/ffmpeg_demuxer_factory.h"
#endif

namespace ave {
namespace media {

DefaultDemuxerFactory::DefaultDemuxerFactory()
    : internal_factory_(std::make_shared<InternalDemuxerFactory>()) {
#ifdef AVE_FFMPEG_DEMUXER
  ffmpeg_factory_ = std::make_shared<FFmpegDemuxerFactory>();
#endif
}

DefaultDemuxerFactory::DefaultDemuxerFactory(
    std::shared_ptr<DemuxerFactory> internal_factory,
    std::shared_ptr<DemuxerFactory> ffmpeg_factory)
    : internal_factory_(std::move(internal_factory)),
      ffmpeg_factory_(std::move(ffmpeg_factory)) {}

std::shared_ptr<Demuxer> DefaultDemuxerFactory::CreateDemuxer(
    std::shared_ptr<DataSource> data_source) {
  return CreateDemuxer(std::move(data_source), {});
}

std::shared_ptr<Demuxer> DefaultDemuxerFactory::CreateDemuxer(
    std::shared_ptr<DataSource> data_source,
    const std::vector<std::string>& preferred_container_mime_types) {
  // Try internal (native) demuxers first
  if (internal_factory_) {
    auto demuxer = internal_factory_->CreateDemuxer(
        data_source, preferred_container_mime_types);
    if (demuxer) {
      AVE_LOG(LS_VERBOSE) << "DefaultDemuxerFactory: using internal demuxer ("
                          << demuxer->name() << ")";
      return demuxer;
    }
  }

  // Fall back to FFmpeg
  if (ffmpeg_factory_) {
    auto demuxer = ffmpeg_factory_->CreateDemuxer(
        std::move(data_source), preferred_container_mime_types);
    if (demuxer) {
      AVE_LOG(LS_INFO) << "DefaultDemuxerFactory: using ffmpeg demuxer ("
                       << demuxer->name() << ")";
      return demuxer;
    }
  }

  AVE_LOG(LS_ERROR) << "DefaultDemuxerFactory: no demuxer could handle input";
  return nullptr;
}

}  // namespace media
}  // namespace ave
