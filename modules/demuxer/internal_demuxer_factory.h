/*
 * internal_demuxer_factory.h
 * Copyright (C) 2026 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef DEMUXER_INTERNAL_DEMUXER_FACTORY_H_
#define DEMUXER_INTERNAL_DEMUXER_FACTORY_H_

#include "demuxer_factory.h"

namespace ave {
namespace media {

// Factory for native media demuxers.
// (as opposed to FFmpeg-based demuxers). Tries each internal demuxer
// in order until one succeeds.
class InternalDemuxerFactory : public DemuxerFactory {
 public:
  InternalDemuxerFactory() = default;
  ~InternalDemuxerFactory() override = default;

  std::shared_ptr<Demuxer> CreateDemuxer(
      std::shared_ptr<DataSource> data_source) override;
  std::shared_ptr<Demuxer> CreateDemuxer(
      std::shared_ptr<DataSource> data_source,
      const std::vector<std::string>& preferred_container_mime_types) override;
};

}  // namespace media
}  // namespace ave

#endif  // DEMUXER_INTERNAL_DEMUXER_FACTORY_H_
