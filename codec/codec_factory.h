/*
 * codec_factory.h
 * Copyright (C) 2024 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef CODEC_FACTORY_H
#define CODEC_FACTORY_H

#include <memory>
#include <string>

#include "base/errors.h"

#include "codec.h"
#include "codec_id.h"

namespace ave {
namespace media {
enum CodecPlatform : uint8_t {
  kDefault = 0,
  kDummy,
  kFFmpeg,
  kAndroidNdkMediaCodec,
  kAndroidJavaMediaCodec,
};

class CodecFactory {
 public:
  static std::shared_ptr<CodecFactory> CreateCodecFactory(
      CodecPlatform platform);

  virtual ~CodecFactory() = default;

  virtual std::vector<CodecInfo> GetSupportedCodecs() = 0;

  virtual bool SupportsTunnel(const CodecConfig&) { return false; }

  // Selects and creates an unconfigured codec using the requested format.
  virtual std::shared_ptr<Codec> CreateCodec(const CodecConfig& config) = 0;

  virtual std::string name() const = 0;
  virtual int16_t priority() const = 0;
};

status_t RegisterCodecFactory(std::shared_ptr<CodecFactory> factory);

std::shared_ptr<Codec> CreateCodec(const CodecConfig& config);

}  // namespace media
}  // namespace ave

#endif /* !CODEC_FACTORY_H */
