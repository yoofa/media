/*
 * mkv_demuxer.cc
 * Copyright (C) 2026 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "mkv_demuxer.h"

#include <span>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <ranges>
#include <string_view>
#include <utility>

#include "base/ave_config.h"
#include "base/logging.h"
#include "media/audio/channel_layout.h"
#include "media/codec/codec_id.h"
#include "media/foundation/color_space.h"
#include "media/foundation/media_mimes.h"

namespace {

struct SubtitleFormat {
  std::string_view matroska_id;
  ave::media::CodecId codec;
  const char* mime;
};

using ave::media::CodecId;
constexpr std::array kSubtitleFormats{
    SubtitleFormat{.matroska_id = "S_TEXT/UTF8",
                   .codec = CodecId::AVE_CODEC_ID_SUBRIP,
                   .mime = "application/x-subrip"},
    SubtitleFormat{.matroska_id = "S_TEXT/ASS",
                   .codec = CodecId::AVE_CODEC_ID_ASS,
                   .mime = "text/x-ssa"},
    SubtitleFormat{.matroska_id = "S_TEXT/SSA",
                   .codec = CodecId::AVE_CODEC_ID_SSA,
                   .mime = "text/x-ssa"},
    SubtitleFormat{.matroska_id = "S_TEXT/WEBVTT",
                   .codec = CodecId::AVE_CODEC_ID_WEBVTT,
                   .mime = "text/vtt"},
    SubtitleFormat{.matroska_id = "D_WEBVTT/SUBTITLES",
                   .codec = CodecId::AVE_CODEC_ID_WEBVTT,
                   .mime = "text/vtt"},
    SubtitleFormat{.matroska_id = "D_WEBVTT/CAPTIONS",
                   .codec = CodecId::AVE_CODEC_ID_WEBVTT,
                   .mime = "text/vtt"},
    SubtitleFormat{.matroska_id = "S_HDMV/PGS",
                   .codec = CodecId::AVE_CODEC_ID_HDMV_PGS_SUBTITLE,
                   .mime = "application/pgs"},
    SubtitleFormat{.matroska_id = "S_VOBSUB",
                   .codec = CodecId::AVE_CODEC_ID_DVD_SUBTITLE,
                   .mime = "application/vobsub"},
};

// The WebM mapping prepends a cue identifier and settings, one line each.
std::string_view WebmVttPayload(std::string_view data) {
  for (int line = 0; line < 2; ++line) {
    const auto end = data.find('\n');
    if (end == data.npos) {
      return {};
    }
    data.remove_prefix(end + 1);
  }
  return data;
}

std::span<const uint8_t> FindDolbyVisionConfig(const uint8_t* data,
                                               size_t size) {
  // A Dolby Vision configuration box follows the base-layer private data.
  for (size_t i = 4; i + 9 <= size; ++i) {
    if (data[i] != 'd' || data[i + 1] != 'v' ||
        (data[i + 2] != 'c' && data[i + 2] != 'v') || data[i + 3] != 'C') {
      continue;
    }
    const uint32_t box_size = (static_cast<uint32_t>(data[i - 4]) << 24) |
                              (static_cast<uint32_t>(data[i - 3]) << 16) |
                              (static_cast<uint32_t>(data[i - 2]) << 8) |
                              data[i - 1];
    if (box_size >= 13 && box_size <= size - (i - 4)) {
      return {data + i + 4, box_size - 8};
    }
  }
  return {};
}

}  // namespace

#include <ebml/EbmlBinary.h>
#include <ebml/EbmlFloat.h>
#include <ebml/EbmlHead.h>
#include <ebml/EbmlMaster.h>
#include <ebml/EbmlSInteger.h>
#include <ebml/EbmlStream.h>
#include <ebml/EbmlString.h>
#include <ebml/EbmlUInteger.h>
#include <ebml/EbmlUnicodeString.h>
#include <ebml/IOCallback.h>

#include <matroska/KaxBlock.h>
#include <matroska/KaxCluster.h>
#include <matroska/KaxCues.h>
#include <matroska/KaxCuesData.h>
#include <matroska/KaxSeekHead.h>
#include <matroska/KaxSegment.h>
#include <matroska/KaxSemantic.h>
#include <matroska/KaxTracks.h>

using libebml::EbmlElement;
using libebml::EbmlHead;
using libebml::EbmlId;
using libebml::EbmlMaster;
using libebml::EDocType;
using libebml::SCOPE_ALL_DATA;
using libebml::seek_beginning;
using libebml::seek_current;
using libebml::seek_end;
using libebml::seek_mode;

using libmatroska::DataBuffer;

using libmatroska::KaxAttached;
using libmatroska::KaxAttachments;
using libmatroska::KaxAudioBitDepth;
using libmatroska::KaxAudioChannels;
using libmatroska::KaxAudioSamplingFreq;
using libmatroska::KaxBlock;
using libmatroska::KaxBlockAddIDExtraData;
using libmatroska::KaxBlockAddIDType;
using libmatroska::KaxBlockAdditionMapping;
using libmatroska::KaxBlockDuration;
using libmatroska::KaxBlockGroup;
using libmatroska::KaxCluster;
using libmatroska::KaxClusterTimestamp;
using libmatroska::KaxCodecDelay;
using libmatroska::KaxCodecID;
using libmatroska::KaxCodecPrivate;
using libmatroska::KaxCueClusterPosition;
using libmatroska::KaxCuePoint;
using libmatroska::KaxCues;
using libmatroska::KaxCueTime;
using libmatroska::KaxCueTrackPositions;
using libmatroska::KaxDuration;
using libmatroska::KaxFileData;
using libmatroska::KaxFileName;
using libmatroska::KaxInfo;
using libmatroska::KaxInternalBlock;
using libmatroska::KaxMimeType;
using libmatroska::KaxSeekHead;
using libmatroska::KaxSeekPreRoll;
using libmatroska::KaxSegment;
using libmatroska::KaxSimpleBlock;
using libmatroska::KaxTimestampScale;
using libmatroska::KaxTrackAudio;
using libmatroska::KaxTrackDefaultDuration;
using libmatroska::KaxTrackEntry;
using libmatroska::KaxTrackNumber;
using libmatroska::KaxTracks;
using libmatroska::KaxTrackType;
using libmatroska::KaxTrackVideo;
using libmatroska::KaxVideoBChromaX;
using libmatroska::KaxVideoBChromaY;
using libmatroska::KaxVideoColour;
using libmatroska::KaxVideoColourMasterMeta;
using libmatroska::KaxVideoColourMatrix;
using libmatroska::KaxVideoColourMaxCLL;
using libmatroska::KaxVideoColourMaxFALL;
using libmatroska::KaxVideoColourPrimaries;
using libmatroska::KaxVideoColourRange;
using libmatroska::KaxVideoColourTransferCharacter;
using libmatroska::KaxVideoGChromaX;
using libmatroska::KaxVideoGChromaY;
using libmatroska::KaxVideoLuminanceMax;
using libmatroska::KaxVideoLuminanceMin;
using libmatroska::KaxVideoPixelHeight;
using libmatroska::KaxVideoPixelWidth;
using libmatroska::KaxVideoRChromaX;
using libmatroska::KaxVideoRChromaY;
using libmatroska::KaxVideoWhitePointChromaX;
using libmatroska::KaxVideoWhitePointChromaY;

namespace ave {
namespace media {

namespace {
bool ReadWebmEncryption(const KaxTrackEntry& entry, MediaMeta& meta) {
  using libebml::FindChild;
  const auto* encodings = FindChild<libmatroska::KaxContentEncodings>(entry);
  if (!encodings) {
    return true;
  }
  const auto* encoding = FindChild<libmatroska::KaxContentEncoding>(*encodings);
  if (!encoding) {
    return false;
  }
  const auto* encryption =
      FindChild<libmatroska::KaxContentEncryption>(*encoding);
  const auto* type = FindChild<libmatroska::KaxContentEncodingType>(*encoding);
  if (!encryption) {
    return encodings->ListSize() == 1 && (!type || type->GetValue() == 0);
  }
  const auto* scope =
      FindChild<libmatroska::KaxContentEncodingScope>(*encoding);
  const auto* algo = FindChild<libmatroska::KaxContentEncAlgo>(*encryption);
  const auto* aes =
      FindChild<libmatroska::KaxContentEncAESSettings>(*encryption);
  const auto* mode =
      aes ? FindChild<libmatroska::KaxAESSettingsCipherMode>(*aes) : nullptr;
  const auto* key = FindChild<libmatroska::KaxContentEncKeyID>(*encryption);
  auto init = std::make_shared<DrmInitData>();
  if (encodings->ListSize() != 1 || !type || type->GetValue() != 1 ||
      (scope && scope->GetValue() != 1) || !algo || algo->GetValue() != 5 ||
      !mode || mode->GetValue() != 1 || !key || !key->GetBuffer() ||
      key->GetSize() != init->default_kid.size() ||
      (meta.stream_type() != MediaType::VIDEO &&
       meta.stream_type() != MediaType::AUDIO)) {
    return false;
  }
  auto& kid = init->default_kid;
  std::copy_n(key->GetBuffer(), kid.size(), kid.begin());
  // Widevine takes the raw WebM key ID instead of an ISO BMFF PSSH box.
  init->schemes.push_back({.uuid = kWidevineUuid,
                           .data = {kid.begin(), kid.end()},
                           .mime = meta.stream_type() == MediaType::VIDEO
                                       ? "video/webm"
                                       : "audio/webm"});
  meta.track_info()->drm = std::move(init);
  return true;
}

// The signal byte is present even on clear lead frames. Partition offsets
// are relative to the payload and alternate between clear and encrypted.
bool ReadWebmFrame(std::span<const uint8_t>& payload,
                   const DrmUuid& kid,
                   std::shared_ptr<const CryptoInfo>& crypto) {
  if (payload.size() < 2) {
    return false;
  }
  const auto flags = payload.front();
  payload = payload.subspan(1);
  if (!flags) {
    return true;
  }
  if ((flags != 1 && flags != 3) || payload.size() <= 8) {
    return false;
  }
  auto info = std::make_shared<CryptoInfo>();
  info->kid = kid;
  std::copy_n(payload.begin(), 8, info->iv.begin());
  payload = payload.subspan(8);
  if (flags == 1) {
    info->subsamples.push_back(
        {.clear_bytes = 0,
         .encrypted_bytes = static_cast<uint32_t>(payload.size())});
  } else {
    // A zero count describes a single clear region (e.g. short AV1 frames).
    const size_t count = payload.front();
    if (payload.size() <= 1 + count * 4) {
      return false;
    }
    auto offsets = payload.subspan(1, count * 4);
    payload = payload.subspan(1 + count * 4);
    uint32_t previous = 0;
    for (size_t i = 0; i <= count; ++i) {
      auto end = static_cast<uint32_t>(payload.size());
      if (i < count) {
        end = 0;
        for (auto byte : offsets.first<4>()) {
          end = (end << 8) | byte;
        }
        offsets = offsets.subspan(4);
      }
      if (end < previous || end > payload.size()) {
        return false;
      }
      if (i % 2 == 0) {
        info->subsamples.push_back(
            {.clear_bytes = end - previous, .encrypted_bytes = 0});
      } else {
        info->subsamples.back().encrypted_bytes = end - previous;
      }
      previous = end;
    }
  }
  crypto = std::move(info);
  return true;
}
}  // namespace

class DataSourceIOCallback : public libebml::IOCallback {
 public:
  explicit DataSourceIOCallback(std::shared_ptr<DataSource> source)
      : source_(std::move(source)) {
    mb_eof = false;
  }
  ~DataSourceIOCallback() override = default;

  std::size_t read(void* buffer, std::size_t size) override {
    if (size == 0 || mb_eof) {
      return 0;
    }
    ssize_t ret = source_->Read(buffer, size);
    if (ret <= 0) {
      mb_eof = true;
      return 0;
    }
    return static_cast<std::size_t>(ret);
  }

  void setFilePointer(int64_t offset, seek_mode mode) override {
    off64_t pos = 0;
    switch (mode) {
      case seek_beginning:
        pos = offset;
        break;
      case seek_end: {
        off64_t total_size = 0;
        source_->GetSize(&total_size);
        pos = total_size - offset;
        break;
      }
      case seek_current: {
        off64_t current_pos = 0;
        source_->GetPosition(&current_pos);
        pos = current_pos + offset;
        break;
      }
    }

    ssize_t ret = source_->Seek(pos, SEEK_SET);
    mb_eof = ret < 0;
  }

  std::size_t write(const void* /* buffer */, std::size_t /* size */) override {
    return 0;
  }

  std::uint64_t getFilePointer() override {
    off64_t pos = 0;
    source_->GetPosition(&pos);
    return static_cast<std::uint64_t>(pos);
  }

  void close() override {}

 private:
  std::shared_ptr<DataSource> source_;
  bool mb_eof;
};

// ========== MkvSource ==========

MkvSource::MkvSource(MkvDemuxer* demuxer,
                     size_t track_index,
                     std::shared_ptr<MediaMeta> format)
    : demuxer_(demuxer),
      track_index_(track_index),
      format_(std::move(format)) {}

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
  return demuxer_->ReadFrame(track_index_, frame, options);
}

// ========== MkvDemuxer ==========

MkvDemuxer::MkvDemuxer(std::shared_ptr<DataSource> data_source)
    : Demuxer(std::move(data_source)),
      en_debug_log_(base::AveConfig::GetInstance().demuxer_logs_enabled()) {
  AVE_LOG(LS_INFO) << "MkvDemuxer created";
}

MkvDemuxer::~MkvDemuxer() {
  delete current_element_;
  delete segment_;
  AVE_LOG(LS_INFO) << "MkvDemuxer destroyed";
}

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
  // libebml reads sequentially through DataSourceIOCallback. Previous
  // demuxer probes use ReadAt(), which may leave the shared DataSource at a
  // non-zero position, so reset it before looking for the EBML header.
  if (data_source_->Seek(0, SEEK_SET) < 0) {
    AVE_LOG(LS_ERROR) << "MkvDemuxer::Init: Failed to seek to file start";
    return media::ERROR_IO;
  }

  io_callback_ = std::make_unique<DataSourceIOCallback>(data_source_);
  stream_ = std::make_unique<libebml::EbmlStream>(*io_callback_);

  try {
    // 1. Find and parse EBML Head
    EbmlElement* head = stream_->FindNextID(EBML_INFO(EbmlHead), UINT64_MAX);
    if (!head) {
      AVE_LOG(LS_ERROR) << "MkvDemuxer::Init: Failed to find EbmlHead";
      return media::ERROR_MALFORMED;
    }
    head->ReadData(stream_->I_O(), SCOPE_ALL_DATA);

    auto* doc_type_el = static_cast<EDocType*>(
        static_cast<EbmlMaster*>(head)->FindFirstElt(EBML_INFO(EDocType)));
    if (!doc_type_el) {
      delete head;
      AVE_LOG(LS_ERROR) << "MkvDemuxer::Init: Failed to find EDocType";
      return media::ERROR_MALFORMED;
    }
    std::string doctype = doc_type_el->GetValue();
    if (doctype != "matroska" && doctype != "webm") {
      delete head;
      AVE_LOG(LS_ERROR) << "MkvDemuxer::Init: Unsupported doctype: " << doctype;
      return media::ERROR_UNSUPPORTED;
    }
    delete head;

    // 2. Find KaxSegment
    segment_ = static_cast<KaxSegment*>(
        stream_->FindNextID(EBML_INFO(KaxSegment), UINT64_MAX));
    if (!segment_) {
      AVE_LOG(LS_ERROR) << "MkvDemuxer::Init: Failed to find KaxSegment";
      return media::ERROR_MALFORMED;
    }

    // 3. Parse KaxSegment children
    int upper = 0;
    uint64_t attachments_offset = 0;
    auto fonts = std::make_shared<std::vector<SubtitleFont>>();
    const auto read_fonts = [&](KaxAttachments& attachments) {
      constexpr size_t kMaxAttachmentBytes = 32 * 1024 * 1024;
      if (!attachments.IsFiniteSize() ||
          attachments.GetSize() > kMaxAttachmentBytes) {
        attachments.SkipData(*stream_, EBML_CLASS_CONTEXT(KaxSegment));
        return;
      }
      attachments.ReadData(stream_->I_O(), SCOPE_ALL_DATA);
      for (auto* element : attachments.GetElementList()) {
        if (EbmlId(*element) != EBML_ID(KaxAttached)) {
          continue;
        }
        const auto* file = static_cast<KaxAttached*>(element);
        const auto* name = static_cast<const KaxFileName*>(
            file->FindFirstElt(EBML_INFO(KaxFileName)));
        const auto* mime = static_cast<const KaxMimeType*>(
            file->FindFirstElt(EBML_INFO(KaxMimeType)));
        const auto* data = static_cast<const KaxFileData*>(
            file->FindFirstElt(EBML_INFO(KaxFileData)));
        if (!name || !mime || !data || !data->GetBuffer() ||
            data->GetSize() == 0) {
          continue;
        }
        const auto type = mime->GetValue();
        const auto filename = name->GetValueUTF8();
        if (type.starts_with("font/") ||
            type == "application/x-truetype-font" ||
            type == "application/vnd.ms-opentype" ||
            filename.ends_with(".ttf") || filename.ends_with(".otf") ||
            filename.ends_with(".ttc")) {
          fonts->push_back({.name = filename,
                            .data = std::make_shared<base::Buffer>(
                                data->GetBuffer(), data->GetSize())});
        }
      }
    };
    EbmlElement* child = stream_->FindNextElement(
        EBML_CLASS_CONTEXT(KaxSegment), upper, UINT64_MAX, true);
    while (child != nullptr && upper <= 0) {
      if (EbmlId(*child) == EBML_ID(KaxInfo)) {
        auto* info = static_cast<KaxInfo*>(child);
        info->ReadData(stream_->I_O(), SCOPE_ALL_DATA);

        auto* tc_scale_el = static_cast<KaxTimestampScale*>(
            info->FindFirstElt(EBML_INFO(KaxTimestampScale)));
        if (tc_scale_el) {
          timecode_scale_ = tc_scale_el->GetValue();
        }

        auto* duration_el = static_cast<KaxDuration*>(
            info->FindFirstElt(EBML_INFO(KaxDuration)));
        if (duration_el) {
          duration_us_ = static_cast<int64_t>(
              duration_el->GetValue() * static_cast<double>(timecode_scale_) /
              1000.0);
        }
      } else if (EbmlId(*child) == EBML_ID(KaxTracks)) {
        auto* tracks = static_cast<KaxTracks*>(child);
        tracks->ReadData(stream_->I_O(), SCOPE_ALL_DATA);

        const std::vector<EbmlElement*>& children = tracks->GetElementList();
        for (EbmlElement* track_el : children) {
          if (EbmlId(*track_el) == EBML_ID(KaxTrackEntry)) {
            auto* entry = static_cast<KaxTrackEntry*>(track_el);

            auto* num_el = static_cast<KaxTrackNumber*>(
                entry->FindFirstElt(EBML_INFO(KaxTrackNumber)));
            auto* type_el = static_cast<KaxTrackType*>(
                entry->FindFirstElt(EBML_INFO(KaxTrackType)));
            auto* codec_el = static_cast<KaxCodecID*>(
                entry->FindFirstElt(EBML_INFO(KaxCodecID)));

            if (!num_el || !type_el || !codec_el) {
              continue;
            }

            uint32_t track_num = num_el->GetValue();
            uint8_t track_type = type_el->GetValue();
            std::string codec_str = codec_el->GetValue();

            MediaType media_type = MediaType::UNKNOWN;
            if (track_type == 1) {
              media_type = MediaType::VIDEO;
            } else if (track_type == 2) {
              media_type = MediaType::AUDIO;
            } else if (track_type == 17) {
              media_type = MediaType::SUBTITLE;
            } else {
              continue;
            }

            // Map Codec
            media::CodecId codec_id = media::CodecId::AVE_CODEC_ID_NONE;
            std::string mime;
            if (media_type == MediaType::SUBTITLE) {
              const auto format = std::ranges::find(
                  kSubtitleFormats, codec_str, &SubtitleFormat::matroska_id);
              if (format == kSubtitleFormats.end()) {
                continue;
              }
              codec_id = format->codec;
              mime = format->mime;
            } else if (codec_str == "V_MPEG4/ISO/AVC") {
              codec_id = media::CodecId::AVE_CODEC_ID_H264;
              mime = media::MEDIA_MIMETYPE_VIDEO_AVC;
            } else if (codec_str == "V_MPEGH/ISO/HEVC") {
              codec_id = media::CodecId::AVE_CODEC_ID_HEVC;
              mime = media::MEDIA_MIMETYPE_VIDEO_HEVC;
            } else if (codec_str == "V_VP8") {
              codec_id = media::CodecId::AVE_CODEC_ID_VP8;
              mime = media::MEDIA_MIMETYPE_VIDEO_VP8;
            } else if (codec_str == "V_VP9") {
              codec_id = media::CodecId::AVE_CODEC_ID_VP9;
              mime = media::MEDIA_MIMETYPE_VIDEO_VP9;
            } else if (codec_str == "V_AV1") {
              codec_id = media::CodecId::AVE_CODEC_ID_AV1;
              mime = media::MEDIA_MIMETYPE_VIDEO_AV1;
            } else if (codec_str == "A_AAC" || codec_str == "A_AAC/MPEG4/LC") {
              codec_id = media::CodecId::AVE_CODEC_ID_AAC;
              mime = "audio/mp4a-latm";
            } else if (codec_str == "A_MPEG/L3") {
              codec_id = media::CodecId::AVE_CODEC_ID_MP3;
              mime = "audio/mpeg";
            } else if (codec_str == "A_VORBIS") {
              codec_id = media::CodecId::AVE_CODEC_ID_VORBIS;
              mime = media::MEDIA_MIMETYPE_AUDIO_VORBIS;
            } else if (codec_str == "A_OPUS") {
              codec_id = media::CodecId::AVE_CODEC_ID_OPUS;
              mime = "audio/opus";
            } else if (codec_str == "A_FLAC") {
              codec_id = media::CodecId::AVE_CODEC_ID_FLAC;
              mime = "audio/flac";
            } else if (codec_str == "A_AC3") {
              codec_id = media::CodecId::AVE_CODEC_ID_AC3;
            } else if (codec_str == "A_EAC3") {
              codec_id = media::CodecId::AVE_CODEC_ID_EAC3;
            } else if (codec_str == "A_TRUEHD") {
              codec_id = media::CodecId::AVE_CODEC_ID_TRUEHD;
            } else if (codec_str == "A_DTS") {
              codec_id = media::CodecId::AVE_CODEC_ID_DTS;
            }
            if (mime.empty() && codec_id != media::CodecId::AVE_CODEC_ID_NONE) {
              mime = media::CodecIdToMime(codec_id);
            }

            auto meta =
                MediaMeta::CreatePtr(media_type, MediaMeta::FormatType::kTrack);
            auto& description = meta->track_info()->description;
            description.id = track_num;
            if (media_type == MediaType::SUBTITLE) {
              description.codec_tag = codec_str;
            }
            if (auto* flag = static_cast<libmatroska::KaxTrackFlagDefault*>(
                    entry->FindFirstElt(
                        EBML_INFO(libmatroska::KaxTrackFlagDefault)));
                !flag || flag->GetValue()) {
              description.disposition |= media::kTrackDefault;
            }
            if (auto* flag = static_cast<libmatroska::KaxTrackFlagForced*>(
                    entry->FindFirstElt(
                        EBML_INFO(libmatroska::KaxTrackFlagForced)));
                flag && flag->GetValue()) {
              description.disposition |= media::kTrackForced;
            }
            if (auto* name =
                    static_cast<libmatroska::KaxTrackName*>(entry->FindFirstElt(
                        EBML_INFO(libmatroska::KaxTrackName)))) {
              description.title = name->GetValueUTF8();
            }
            if (auto* ietf = static_cast<libmatroska::KaxLanguageIETF*>(
                    entry->FindFirstElt(
                        EBML_INFO(libmatroska::KaxLanguageIETF)));
                ietf && !ietf->GetValue().empty()) {
              description.language = ietf->GetValue();
            } else if (auto* language =
                           static_cast<libmatroska::KaxTrackLanguage*>(
                               entry->FindFirstElt(
                                   EBML_INFO(libmatroska::KaxTrackLanguage)))) {
              description.language = language->GetValue();
            }
            meta->SetStreamType(media_type);
            meta->SetCodec(codec_id);

            if (!ReadWebmEncryption(*entry, *meta)) {
              delete child;
              return media::ERROR_UNSUPPORTED;
            }

            // Codec private data
            auto* private_el = static_cast<KaxCodecPrivate*>(
                entry->FindFirstElt(EBML_INFO(KaxCodecPrivate)));
            std::span<const uint8_t> dv;
            if (private_el && private_el->GetSize() > 0) {
              const auto* data =
                  static_cast<const uint8_t*>(private_el->GetBuffer());
              size_t size = private_el->GetSize();
              if (media_type == MediaType::VIDEO) {
                dv = FindDolbyVisionConfig(data, size);
                if (!dv.empty()) {
                  size = dv.data() - data - 8;
                }
              }
              if (size > 0) {
                meta->SetPrivateData(size, data);
              }
            }
            if (media_type == MediaType::VIDEO) {
              // Matroska stores a Dolby Vision configuration record in the
              // extra data for a dvcC or dvvC BlockAdditionMapping.
              for (auto* element : entry->GetElementList()) {
                if (EbmlId(*element) != EBML_ID(KaxBlockAdditionMapping)) {
                  continue;
                }
                auto* mapping = static_cast<KaxBlockAdditionMapping*>(element);
                auto* type = static_cast<KaxBlockAddIDType*>(
                    mapping->FindFirstElt(EBML_INFO(KaxBlockAddIDType)));
                auto* extra = static_cast<KaxBlockAddIDExtraData*>(
                    mapping->FindFirstElt(EBML_INFO(KaxBlockAddIDExtraData)));
                if (type &&
                    (type->GetValue() == 0x64766343 ||
                     type->GetValue() == 0x64767643) &&
                    extra && extra->GetSize() >= 5) {
                  dv = {extra->GetBuffer(), 5};
                  break;
                }
              }
            }
            if (!dv.empty()) {
              mime = media::MEDIA_MIMETYPE_VIDEO_DOLBY_VISION;
              meta->SetCodecProfile(dv[2] >> 1);
              meta->SetCodecLevel(((dv[2] & 1) << 5) | (dv[3] >> 3));
            }
            if (!mime.empty()) {
              meta->SetMime(mime.c_str());
            }

            // Video parameters
            if (media_type == MediaType::VIDEO) {
              auto* video = static_cast<KaxTrackVideo*>(
                  entry->FindFirstElt(EBML_INFO(KaxTrackVideo)));
              if (video) {
                auto* width_el = static_cast<KaxVideoPixelWidth*>(
                    video->FindFirstElt(EBML_INFO(KaxVideoPixelWidth)));
                auto* height_el = static_cast<KaxVideoPixelHeight*>(
                    video->FindFirstElt(EBML_INFO(KaxVideoPixelHeight)));
                if (width_el) {
                  meta->SetWidth(static_cast<int32_t>(width_el->GetValue()));
                }
                if (height_el) {
                  meta->SetHeight(static_cast<int32_t>(height_el->GetValue()));
                }

                auto* colour = static_cast<KaxVideoColour*>(
                    video->FindFirstElt(EBML_INFO(KaxVideoColour)));
                if (colour) {
                  media::ColorSpace color_space;

                  auto* matrix_el = static_cast<KaxVideoColourMatrix*>(
                      colour->FindFirstElt(EBML_INFO(KaxVideoColourMatrix)));
                  if (matrix_el) {
                    color_space.set_matrix_from_uint8(
                        static_cast<uint8_t>(matrix_el->GetValue()));
                  }

                  auto* range_el = static_cast<KaxVideoColourRange*>(
                      colour->FindFirstElt(EBML_INFO(KaxVideoColourRange)));
                  if (range_el) {
                    color_space.set_range_from_uint8(
                        static_cast<uint8_t>(range_el->GetValue()));
                  }

                  auto* transfer_el =
                      static_cast<KaxVideoColourTransferCharacter*>(
                          colour->FindFirstElt(
                              EBML_INFO(KaxVideoColourTransferCharacter)));
                  if (transfer_el) {
                    color_space.set_transfer_from_uint8(
                        static_cast<uint8_t>(transfer_el->GetValue()));
                  }

                  auto* primaries_el = static_cast<KaxVideoColourPrimaries*>(
                      colour->FindFirstElt(EBML_INFO(KaxVideoColourPrimaries)));
                  if (primaries_el) {
                    color_space.set_primaries_from_uint8(
                        static_cast<uint8_t>(primaries_el->GetValue()));
                  }

                  // Handle HDR static metadata
                  media::HdrMetadata hdr_metadata;
                  bool has_hdr_metadata = false;

                  auto* max_cll_el = static_cast<KaxVideoColourMaxCLL*>(
                      colour->FindFirstElt(EBML_INFO(KaxVideoColourMaxCLL)));
                  if (max_cll_el) {
                    hdr_metadata.max_content_light_level =
                        static_cast<int32_t>(max_cll_el->GetValue());
                    has_hdr_metadata = true;
                  }

                  auto* max_fall_el = static_cast<KaxVideoColourMaxFALL*>(
                      colour->FindFirstElt(EBML_INFO(KaxVideoColourMaxFALL)));
                  if (max_fall_el) {
                    hdr_metadata.max_frame_average_light_level =
                        static_cast<int32_t>(max_fall_el->GetValue());
                    has_hdr_metadata = true;
                  }

                  auto* master_meta = static_cast<KaxVideoColourMasterMeta*>(
                      colour->FindFirstElt(
                          EBML_INFO(KaxVideoColourMasterMeta)));
                  if (master_meta) {
                    has_hdr_metadata = true;
                    auto* rx = static_cast<KaxVideoRChromaX*>(
                        master_meta->FindFirstElt(EBML_INFO(KaxVideoRChromaX)));
                    auto* ry = static_cast<KaxVideoRChromaY*>(
                        master_meta->FindFirstElt(EBML_INFO(KaxVideoRChromaY)));
                    auto* gx = static_cast<KaxVideoGChromaX*>(
                        master_meta->FindFirstElt(EBML_INFO(KaxVideoGChromaX)));
                    auto* gy = static_cast<KaxVideoGChromaY*>(
                        master_meta->FindFirstElt(EBML_INFO(KaxVideoGChromaY)));
                    auto* bx = static_cast<KaxVideoBChromaX*>(
                        master_meta->FindFirstElt(EBML_INFO(KaxVideoBChromaX)));
                    auto* by = static_cast<KaxVideoBChromaY*>(
                        master_meta->FindFirstElt(EBML_INFO(KaxVideoBChromaY)));
                    auto* wx = static_cast<KaxVideoWhitePointChromaX*>(
                        master_meta->FindFirstElt(
                            EBML_INFO(KaxVideoWhitePointChromaX)));
                    auto* wy = static_cast<KaxVideoWhitePointChromaY*>(
                        master_meta->FindFirstElt(
                            EBML_INFO(KaxVideoWhitePointChromaY)));
                    auto* lum_max = static_cast<KaxVideoLuminanceMax*>(
                        master_meta->FindFirstElt(
                            EBML_INFO(KaxVideoLuminanceMax)));
                    auto* lum_min = static_cast<KaxVideoLuminanceMin*>(
                        master_meta->FindFirstElt(
                            EBML_INFO(KaxVideoLuminanceMin)));

                    if (rx) {
                      hdr_metadata.mastering_metadata.primary_r.x =
                          static_cast<float>(rx->GetValue());
                    }
                    if (ry) {
                      hdr_metadata.mastering_metadata.primary_r.y =
                          static_cast<float>(ry->GetValue());
                    }
                    if (gx) {
                      hdr_metadata.mastering_metadata.primary_g.x =
                          static_cast<float>(gx->GetValue());
                    }
                    if (gy) {
                      hdr_metadata.mastering_metadata.primary_g.y =
                          static_cast<float>(gy->GetValue());
                    }
                    if (bx) {
                      hdr_metadata.mastering_metadata.primary_b.x =
                          static_cast<float>(bx->GetValue());
                    }
                    if (by) {
                      hdr_metadata.mastering_metadata.primary_b.y =
                          static_cast<float>(by->GetValue());
                    }
                    if (wx) {
                      hdr_metadata.mastering_metadata.white_point.x =
                          static_cast<float>(wx->GetValue());
                    }
                    if (wy) {
                      hdr_metadata.mastering_metadata.white_point.y =
                          static_cast<float>(wy->GetValue());
                    }
                    if (lum_max) {
                      hdr_metadata.mastering_metadata.luminance_max =
                          static_cast<float>(lum_max->GetValue());
                    }
                    if (lum_min) {
                      hdr_metadata.mastering_metadata.luminance_min =
                          static_cast<float>(lum_min->GetValue());
                    }
                  }

                  if (has_hdr_metadata) {
                    color_space.set_hdr_metadata(&hdr_metadata);
                  }

                  meta->SetColorSpace(color_space);
                }
              }
            } else if (media_type == MediaType::AUDIO) {
              if (codec_id == media::CodecId::AVE_CODEC_ID_OPUS) {
                auto& info = meta->track_info()->audio();
                if (auto* delay = static_cast<KaxCodecDelay*>(
                        entry->FindFirstElt(EBML_INFO(KaxCodecDelay)))) {
                  info.codec_delay_ns = delay->GetValue();
                }
                if (auto* preroll = static_cast<KaxSeekPreRoll*>(
                        entry->FindFirstElt(EBML_INFO(KaxSeekPreRoll)))) {
                  info.seek_preroll_ns = preroll->GetValue();
                }
              }
              // Audio parameters
              auto* audio = static_cast<KaxTrackAudio*>(
                  entry->FindFirstElt(EBML_INFO(KaxTrackAudio)));
              if (audio) {
                auto* freq_el = static_cast<KaxAudioSamplingFreq*>(
                    audio->FindFirstElt(EBML_INFO(KaxAudioSamplingFreq)));
                auto* chan_el = static_cast<KaxAudioChannels*>(
                    audio->FindFirstElt(EBML_INFO(KaxAudioChannels)));
                auto* depth_el = static_cast<KaxAudioBitDepth*>(
                    audio->FindFirstElt(EBML_INFO(KaxAudioBitDepth)));

                if (freq_el) {
                  meta->SetSampleRate(
                      static_cast<uint32_t>(freq_el->GetValue()));
                }
                if (chan_el) {
                  const auto channels = chan_el->GetValue();
                  if (channels <= INT32_MAX) {
                    meta->track_info()->audio().channel_count =
                        static_cast<int32_t>(channels);
                  }
                  meta->SetChannelLayout(
                      media::GuessChannelLayout(static_cast<int>(channels)));
                }
                if (depth_el) {
                  meta->SetBitsPerSample(
                      static_cast<int16_t>(depth_el->GetValue()));
                }
              }
            }

            uint64_t def_dur_ns = 0;
            auto* def_dur_el = static_cast<KaxTrackDefaultDuration*>(
                entry->FindFirstElt(EBML_INFO(KaxTrackDefaultDuration)));
            if (def_dur_el) {
              def_dur_ns = def_dur_el->GetValue();
            }

            // MediaMeta stores track duration by media type. The container
            // format is MediaType::UNKNOWN, so preserve the segment duration
            // on each track for GenericSource to report to the player.
            if (duration_us_ > 0) {
              meta->SetDuration(base::TimeDelta::Micros(duration_us_));
            }

            size_t idx = tracks_.size();
            std::shared_ptr<MkvSource> source =
                std::make_shared<MkvSource>(this, idx, meta);
            tracks_.push_back({.track_num = track_num,
                               .track_index = idx,
                               .meta = meta,
                               .type = media_type,
                               .packet_queue = {},
                               .default_duration_ns = def_dur_ns,
                               .source = source});
          }
        }
      } else if (EbmlId(*child) == EBML_ID(KaxSeekHead)) {
        auto* seek_head = static_cast<KaxSeekHead*>(child);
        seek_head->ReadData(stream_->I_O(), SCOPE_ALL_DATA);
        if (auto* entry = seek_head->FindFirstOf(EBML_INFO(KaxCues))) {
          if (const int64_t offset = entry->Location(); offset >= 0) {
            cues_offset_ =
                segment_->GetGlobalPosition(static_cast<uint64_t>(offset));
          }
        }
        if (auto* entry = seek_head->FindFirstOf(EBML_INFO(KaxAttachments))) {
          if (const int64_t offset = entry->Location(); offset >= 0) {
            attachments_offset =
                segment_->GetGlobalPosition(static_cast<uint64_t>(offset));
          }
        }
      } else if (EbmlId(*child) == EBML_ID(KaxAttachments)) {
        read_fonts(*static_cast<KaxAttachments*>(child));
      } else if (EbmlId(*child) == EBML_ID(KaxCues)) {
        auto* cues = static_cast<KaxCues*>(child);
        cues->ReadData(stream_->I_O(), SCOPE_ALL_DATA);
        ParseCues(cues);
      } else if (EbmlId(*child) == EBML_ID(KaxCluster)) {
        first_cluster_offset_ = child->GetElementPosition();
        stream_->I_O().setFilePointer(
            static_cast<int64_t>(first_cluster_offset_));
        delete child;
        break;
      } else {
        child->SkipData(*stream_, EBML_CLASS_CONTEXT(KaxSegment));
      }

      delete child;
      child = stream_->FindNextElement(EBML_CLASS_CONTEXT(KaxSegment), upper,
                                       UINT64_MAX, true);
    }
    const auto uses_fonts = [](const MkvTrack& track) {
      return track.meta->codec() == CodecId::AVE_CODEC_ID_ASS ||
             track.meta->codec() == CodecId::AVE_CODEC_ID_SSA;
    };
    if (std::ranges::any_of(tracks_, uses_fonts)) {
      off64_t file_size = 0;
      if (fonts->empty() && attachments_offset > first_cluster_offset_ &&
          data_source_->GetSize(&file_size) == OK &&
          std::cmp_less(attachments_offset, file_size)) {
        try {
          stream_->I_O().setFilePointer(
              static_cast<int64_t>(attachments_offset));
          int attachment_level = 0;
          std::unique_ptr<EbmlElement> element(stream_->FindNextElement(
              EBML_CLASS_CONTEXT(KaxSegment), attachment_level,
              static_cast<uint64_t>(file_size) - attachments_offset, true));
          if (element && element->GetElementPosition() == attachments_offset &&
              EbmlId(*element) == EBML_ID(KaxAttachments)) {
            read_fonts(*static_cast<KaxAttachments*>(element.get()));
          }
        } catch (...) {
          AVE_LOG(LS_WARNING) << "Matroska could not read font attachments";
        }
        stream_->I_O().setFilePointer(
            static_cast<int64_t>(first_cluster_offset_));
      }
      if (!fonts->empty()) {
        for (auto& track : tracks_) {
          if (uses_fonts(track)) {
            track.meta->track_info()->subtitle_fonts = fonts;
          }
        }
      }
    }
  } catch (...) {
    AVE_LOG(LS_ERROR) << "MkvDemuxer::Init: Exception during init parsing";
    return media::ERROR_MALFORMED;
  }

  if (tracks_.empty()) {
    AVE_LOG(LS_ERROR) << "MkvDemuxer::Init: No valid tracks found";
    return media::ERROR_MALFORMED;
  }

  source_format_ =
      MediaMeta::CreatePtr(MediaType::UNKNOWN, MediaMeta::FormatType::kTrack);
  if (duration_us_ > 0) {
    source_format_->SetDuration(base::TimeDelta::Micros(duration_us_));
  }

  return OK;
}

status_t MkvDemuxer::GetFormat(std::shared_ptr<MediaMeta>& format) {
  format = source_format_;
  return OK;
}

size_t MkvDemuxer::GetTrackCount() {
  return tracks_.size();
}

status_t MkvDemuxer::GetTrackFormat(std::shared_ptr<MediaMeta>& format,
                                    size_t track_index) {
  if (track_index >= tracks_.size()) {
    return BAD_VALUE;
  }
  format = tracks_[track_index].meta;
  return OK;
}

std::shared_ptr<MediaSource> MkvDemuxer::GetTrack(size_t track_index) {
  if (track_index >= tracks_.size()) {
    return nullptr;
  }
  return tracks_[track_index].source;
}

status_t MkvDemuxer::ReadFrame(size_t track_index,
                               std::shared_ptr<MediaFrame>& frame,
                               const MediaSource::ReadOptions* options) {
  std::scoped_lock lock(mutex_);

  if (track_index >= tracks_.size()) {
    return BAD_VALUE;
  }

  auto& track = tracks_[track_index];

  if (options) {
    int64_t seek_time_us = -1;
    MediaSource::ReadOptions::SeekMode mode =
        MediaSource::ReadOptions::SEEK_PREVIOUS_SYNC;
    if (options->GetSeekTo(&seek_time_us, &mode)) {
      // 1. Clear all track packet queues
      for (auto& t : tracks_) {
        t.packet_queue.clear();
      }

      LoadSeekCues();
      uint64_t target_file_pos = first_cluster_offset_;
      int64_t landing_us = 0;
      if (!cues_.empty()) {
        const auto target_us = static_cast<uint64_t>(seek_time_us);
        const auto after =
            std::ranges::lower_bound(cues_, target_us, {}, &MkvCue::time_us);
        auto cue = after;
        if (after == cues_.end() ||
            (after != cues_.begin() && after->time_us != target_us &&
             (mode == MediaSource::ReadOptions::SEEK_PREVIOUS_SYNC ||
              (mode != MediaSource::ReadOptions::SEEK_NEXT_SYNC &&
               target_us - std::prev(after)->time_us <=
                   after->time_us - target_us)))) {
          --cue;
        }
        target_file_pos = cue->file_pos;
        landing_us = static_cast<int64_t>(cue->time_us);
      }

      RestoreIndexedSubtitles(target_file_pos, landing_us);
      RestoreUnindexedPgs(target_file_pos, landing_us);
      ResetClusterCursor(target_file_pos);
    }
  }

  while (track.packet_queue.empty()) {
    if (options && options->GetNonBlocking() &&
        track.type == MediaType::SUBTITLE) {
      return WOULD_BLOCK;
    }
    status_t err = ReadNextBlock();
    if (err != OK) {
      return err;
    }
  }

  frame = track.packet_queue.front();
  track.packet_queue.pop_front();
  AVE_LOG_IF(LS_VERBOSE, en_debug_log_)
      << "MkvDemuxer frame: track=" << track_index
      << " pts_us=" << frame->meta()->pts().us()
      << " dts_us=" << frame->meta()->dts().us() << " size=" << frame->size()
      << " queued=" << track.packet_queue.size();
  return OK;
}

status_t MkvDemuxer::ReadNextBlock(uint64_t pgs_scan_end) {
  while (true) {
    if (current_element_ == nullptr) {
      int upper = 0;
      current_element_ = stream_->FindNextElement(
          EBML_CLASS_CONTEXT(KaxSegment), upper,
          pgs_scan_end
              ? pgs_scan_end -
                    std::min(pgs_scan_end, stream_->I_O().getFilePointer())
              : UINT64_MAX,
          true);
      if (current_element_ == nullptr) {
        return media::ERROR_END_OF_STREAM;
      }
      if (upper > 0) {
        delete current_element_;
        current_element_ = nullptr;
        return media::ERROR_END_OF_STREAM;
      }
    }

    if (pgs_scan_end &&
        current_element_->GetElementPosition() >= pgs_scan_end) {
      return media::ERROR_END_OF_STREAM;
    }

    if (EbmlId(*current_element_) == EBML_ID(KaxCluster)) {
      current_cluster_ = static_cast<KaxCluster*>(current_element_);

      int cluster_upper = 0;
      EbmlElement* cluster_child = stream_->FindNextElement(
          EBML_CLASS_CONTEXT(KaxCluster), cluster_upper, UINT64_MAX, true);

      while (cluster_child != nullptr) {
        if (cluster_upper > 0) {
          delete current_element_;
          current_element_ = cluster_child;
          current_cluster_ = nullptr;
          upper_level_ = cluster_upper - 1;
          break;
        }

        if (pgs_scan_end &&
            (cluster_child->GetDataStart() >= pgs_scan_end ||
             cluster_child->GetSize() >
                 pgs_scan_end - cluster_child->GetDataStart())) {
          delete cluster_child;
          return media::ERROR_END_OF_STREAM;
        }

        if (EbmlId(*cluster_child) == EBML_ID(KaxClusterTimestamp)) {
          auto* tc = static_cast<KaxClusterTimestamp*>(cluster_child);
          tc->ReadData(stream_->I_O(), SCOPE_ALL_DATA);
          uint64_t cluster_timecode = tc->GetValue();
          current_cluster_->InitTimestamp(
              cluster_timecode, static_cast<int64_t>(timecode_scale_));
        } else if (EbmlId(*cluster_child) == EBML_ID(KaxSimpleBlock)) {
          auto* sb = static_cast<KaxSimpleBlock*>(cluster_child);
          sb->ReadData(stream_->I_O(), SCOPE_ALL_DATA);
          sb->SetParent(*current_cluster_);
          EnqueueFramesFromBlock(*sb, 0, pgs_scan_end != 0);

          delete cluster_child;
          return OK;
        } else if (EbmlId(*cluster_child) == EBML_ID(KaxBlockGroup)) {
          auto* bg = static_cast<KaxBlockGroup*>(cluster_child);
          bg->ReadData(stream_->I_O(), SCOPE_ALL_DATA);
          bg->SetParent(*current_cluster_);

          auto* block =
              static_cast<KaxBlock*>(bg->FindFirstElt(EBML_INFO(KaxBlock)));
          if (block) {
            auto* duration_el = static_cast<KaxBlockDuration*>(
                bg->FindFirstElt(EBML_INFO(KaxBlockDuration)));
            uint64_t duration = 0;
            if (duration_el) {
              duration = duration_el->GetValue();
            }
            EnqueueFramesFromBlock(*block, duration, pgs_scan_end != 0);
          }

          delete cluster_child;
          return OK;
        } else {
          cluster_child->SkipData(*stream_, EBML_CLASS_CONTEXT(KaxCluster));
        }

        delete cluster_child;
        cluster_child = stream_->FindNextElement(
            EBML_CLASS_CONTEXT(KaxCluster), cluster_upper, UINT64_MAX, true);
      }

      if (cluster_child == nullptr) {
        delete current_element_;
        current_element_ = nullptr;
        current_cluster_ = nullptr;
      }
    } else {
      current_element_->SkipData(*stream_, EBML_CLASS_CONTEXT(KaxSegment));
      delete current_element_;
      current_element_ = nullptr;
    }
  }
}

void MkvDemuxer::EnqueueFramesFromBlock(KaxInternalBlock& block,
                                        uint64_t duration_scale_units,
                                        bool pgs_only) {
  uint32_t track_num = block.TrackNum();
  MkvTrack* track = FindTrackByNumber(track_num);
  if (!track || (pgs_only && track->meta->codec() !=
                                 CodecId::AVE_CODEC_ID_HDMV_PGS_SUBTITLE)) {
    return;
  }

  unsigned int num_frames = block.NumberFrames();
  uint64_t block_timestamp_ns = block.GlobalTimestamp();

  uint64_t default_duration_ns = track->default_duration_ns;
  uint64_t frame_duration_ns = default_duration_ns;

  if (duration_scale_units > 0 && num_frames > 0) {
    frame_duration_ns = (duration_scale_units * timecode_scale_) / num_frames;
  }

  for (unsigned int i = 0; i < num_frames; ++i) {
    DataBuffer& buf = block.GetBuffer(i);
    uint32_t size = buf.Size();
    const uint8_t* data = buf.Buffer();
    if (size == 0 || data == nullptr) {
      continue;
    }

    if (track->type == MediaType::SUBTITLE &&
        (size > 65536 ||
         (track->meta->codec() == CodecId::AVE_CODEC_ID_SUBRIP &&
          frame_duration_ns == 0))) {
      continue;
    }
    if (track->type == MediaType::SUBTITLE &&
        track->packet_queue.size() >= 256) {
      track->packet_queue.pop_front();
    }
    if (track->type == MediaType::SUBTITLE &&
        track->meta->track_info()->description.codec_tag.starts_with(
            "D_WEBVTT/")) {
      const auto payload =
          WebmVttPayload({reinterpret_cast<const char*>(data), size});
      if (payload.empty()) {
        continue;
      }
      size = static_cast<uint32_t>(payload.size());
      data = reinterpret_cast<const uint8_t*>(payload.data());
    }
    std::shared_ptr<const CryptoInfo> crypto;
    if (const auto& drm = track->meta->track_info()->drm) {
      std::span payload(data, size);
      if (!ReadWebmFrame(payload, drm->default_kid, crypto)) {
        continue;
      }
      data = payload.data();
      size = static_cast<uint32_t>(payload.size());
    }
    std::shared_ptr<MediaFrame> frame =
        MediaFrame::CreateShared(size, track->type);
    if (!frame) {
      continue;
    }
    memcpy(frame->data(), data, size);
    frame->setRange(0, size);

    uint64_t frame_pts_ns = block_timestamp_ns + i * frame_duration_ns;
    frame->meta()->SetPts(base::Timestamp::Micros(frame_pts_ns / 1000));
    frame->meta()->SetDts(base::Timestamp::Micros(frame_pts_ns / 1000));
    frame->meta()->SetDuration(
        base::TimeDelta::Micros(frame_duration_ns / 1000));
    frame->meta()->sample_info()->crypto = std::move(crypto);
    frame->meta()->SetCodec(track->meta->codec());
    frame->meta()->SetStreamType(track->type);

    track->packet_queue.push_back(std::move(frame));
  }
}

void MkvDemuxer::LoadSeekCues() {
  if (!cues_.empty() || cues_offset_ == 0) {
    return;
  }

  // Tail cues need only be read on the first seek.
  const auto offset = std::exchange(cues_offset_, 0);
  off64_t file_size = 0;
  if (data_source_->GetSize(&file_size) != OK || file_size <= 0 ||
      std::cmp_greater_equal(offset, file_size)) {
    return;
  }

  try {
    stream_->I_O().setFilePointer(static_cast<int64_t>(offset));
    int upper = 0;
    std::unique_ptr<EbmlElement> element(stream_->FindNextElement(
        EBML_CLASS_CONTEXT(KaxSegment), upper,
        static_cast<uint64_t>(file_size) - offset, true));
    if (element && element->GetElementPosition() == offset &&
        EbmlId(*element) == EBML_ID(KaxCues)) {
      auto* cues = static_cast<KaxCues*>(element.get());
      cues->ReadData(stream_->I_O(), SCOPE_ALL_DATA);
      ParseCues(cues);
    }
  } catch (...) {
    AVE_LOG(LS_WARNING) << "Matroska seek could not read cues";
  }
}

void MkvDemuxer::ParseCues(KaxCues* cues) {
  cues_.clear();
  subtitle_index_.clear();
  for (auto* element : cues->GetElementList()) {
    if (EbmlId(*element) != EBML_ID(KaxCuePoint)) {
      continue;
    }
    auto* point = static_cast<KaxCuePoint*>(element);
    auto* time =
        static_cast<KaxCueTime*>(point->FindFirstElt(EBML_INFO(KaxCueTime)));
    if (!time || !timecode_scale_ ||
        time->GetValue() > INT64_MAX / timecode_scale_) {
      continue;
    }
    auto start = time->GetValue() * timecode_scale_ / 1000;
    bool added = false;
    for (auto* child : point->GetElementList()) {
      if (EbmlId(*child) != EBML_ID(KaxCueTrackPositions)) {
        continue;
      }
      auto* pos = static_cast<KaxCueTrackPositions*>(child);
      auto* cluster = static_cast<KaxCueClusterPosition*>(
          pos->FindFirstElt(EBML_INFO(KaxCueClusterPosition)));
      auto* number = static_cast<libmatroska::KaxCueTrack*>(
          pos->FindFirstElt(EBML_INFO(libmatroska::KaxCueTrack)));
      if (!cluster || !number || number->GetValue() > UINT32_MAX) {
        continue;
      }
      auto offset = segment_->GetGlobalPosition(cluster->GetValue());
      auto* track =
          FindTrackByNumber(static_cast<uint32_t>(number->GetValue()));
      if (track && track->type == MediaType::SUBTITLE) {
        const auto codec = track->meta->codec();
        const bool bitmap = codec == CodecId::AVE_CODEC_ID_HDMV_PGS_SUBTITLE ||
                            codec == CodecId::AVE_CODEC_ID_DVD_SUBTITLE;
        if (!bitmap && codec != CodecId::AVE_CODEC_ID_SUBRIP &&
            codec != CodecId::AVE_CODEC_ID_WEBVTT &&
            codec != CodecId::AVE_CODEC_ID_ASS &&
            codec != CodecId::AVE_CODEC_ID_SSA) {
          continue;
        }
        auto* duration = static_cast<libmatroska::KaxCueDuration*>(
            pos->FindFirstElt(EBML_INFO(libmatroska::KaxCueDuration)));
        auto* relative = static_cast<libmatroska::KaxCueRelativePosition*>(
            pos->FindFirstElt(EBML_INFO(libmatroska::KaxCueRelativePosition)));
        const bool has_duration =
            duration && duration->GetValue() <= INT64_MAX / timecode_scale_;
        if (relative && (bitmap || has_duration) &&
            subtitle_index_.size() < 100000) {
          subtitle_index_.push_back(
              {.start_us = static_cast<int64_t>(start),
               .end_us = static_cast<int64_t>(
                   start + (has_duration
                                ? duration->GetValue() * timecode_scale_ / 1000
                                : 0)),
               .cluster = offset,
               .relative = relative->GetValue(),
               .track = track->track_num});
        }
      } else if (!added) {
        cues_.push_back({.time_us = start, .file_pos = offset});
        added = true;
      }
    }
  }
  std::ranges::sort(cues_, {}, &MkvCue::time_us);
  std::ranges::stable_sort(subtitle_index_, {}, &SubtitleIndexEntry::start_us);
}

void MkvDemuxer::RestoreIndexedSubtitles(uint64_t cluster,
                                         int64_t position_us) {
  // Called only during the main media seek, before installing its new cursor.
  if (subtitle_index_.empty()) {
    return;
  }
  auto& io = stream_->I_O();
  std::map<uint32_t, int> bitmap_packets;
  for (const auto& entry : subtitle_index_ | std::views::reverse) {
    if (entry.cluster >= cluster || position_us < entry.start_us) {
      continue;
    }
    auto* track = FindTrackByNumber(entry.track);
    if (!track || entry.cluster > INT64_MAX) {
      continue;
    }
    const bool pgs =
        track->meta->codec() == CodecId::AVE_CODEC_ID_HDMV_PGS_SUBTITLE;
    const bool vobsub =
        track->meta->codec() == CodecId::AVE_CODEC_ID_DVD_SUBTITLE;
    // PGS may need an epoch replay. A VobSub packet contains its own state.
    if ((!pgs && !vobsub && position_us >= entry.end_us) ||
        (pgs && bitmap_packets[entry.track]++ >= 64) ||
        (vobsub && bitmap_packets[entry.track]++ >= 1)) {
      continue;
    }
    try {
      io.setFilePointer(static_cast<int64_t>(entry.cluster));

      std::unique_ptr<EbmlElement> header(
          stream_->FindNextID(EBML_INFO(KaxCluster), UINT64_MAX));
      if (!header || EbmlId(*header) != EBML_ID(KaxCluster) ||
          header->GetElementPosition() != entry.cluster ||
          header->GetDataStart() > INT64_MAX ||
          entry.relative > INT64_MAX - header->GetDataStart()) {
        continue;
      }
      auto offset = header->GetDataStart() + entry.relative;
      io.setFilePointer(static_cast<int64_t>(offset));
      uint8_t id = 0;
      if (io.read(&id, 1) != 1 || (id != 0xa3 && id != 0xa0)) {
        continue;
      }
      io.setFilePointer(static_cast<int64_t>(offset));
      const bool simple = id == 0xa3;
      std::unique_ptr<EbmlElement> child(stream_->FindNextID(
          simple ? EBML_INFO(KaxSimpleBlock) : EBML_INFO(KaxBlockGroup),
          128 * 1024));
      if (!child || child->GetElementPosition() != offset ||
          child->GetSize() > 128 * 1024) {
        continue;
      }
      child->ReadData(io, SCOPE_ALL_DATA);
      KaxInternalBlock* block =
          simple ? static_cast<KaxInternalBlock*>(
                       static_cast<KaxSimpleBlock*>(child.get()))
                 : static_cast<KaxBlock*>(
                       static_cast<KaxBlockGroup&>(*child).FindFirstElt(
                           EBML_INFO(KaxBlock)));
      if (!block || block->TrackNum() != entry.track ||
          block->NumberFrames() != 1) {
        continue;
      }
      auto& buf = block->GetBuffer(0);
      if (buf.Size() > 0 && buf.Size() <= 65536 && buf.Buffer()) {
        auto payload = std::string_view(
            reinterpret_cast<const char*>(buf.Buffer()), buf.Size());
        if (track->meta->track_info()->description.codec_tag.starts_with(
                "D_WEBVTT/")) {
          payload = WebmVttPayload(payload);
          if (payload.empty()) {
            continue;
          }
        }
        auto frame =
            MediaFrame::CreateShared(payload.size(), MediaType::SUBTITLE);
        std::memcpy(frame->data(), payload.data(), payload.size());
        frame->meta()
            ->SetPts(base::Timestamp::Micros(entry.start_us))
            .SetDts(base::Timestamp::Micros(entry.start_us))
            .SetDuration(base::TimeDelta::Micros(entry.end_us - entry.start_us))
            .SetCodec(track->meta->codec());
        if (track->packet_queue.size() >= 256) {
          track->packet_queue.pop_front();
        }
        track->packet_queue.push_front(std::move(frame));
        const auto* bytes = buf.Buffer();
        // A display-set PCS at the start of the packet marks an epoch.
        if (pgs && buf.Size() >= 14 && bytes[0] == 0x16 &&
            (bytes[10] & 0x80) != 0) {
          bitmap_packets[entry.track] = 64;
        }
      }
    } catch (...) {
      AVE_LOG(LS_VERBOSE) << "Invalid Matroska subtitle seek index";
    }
  }
}

void MkvDemuxer::ResetClusterCursor(uint64_t offset) {
  delete current_element_;
  current_element_ = nullptr;
  current_cluster_ = nullptr;
  upper_level_ = 0;
  stream_->I_O().setFilePointer(static_cast<int64_t>(offset));
}

void MkvDemuxer::RestoreUnindexedPgs(uint64_t cluster, int64_t position_us) {
  const auto needs_scan = [](const MkvTrack& track) {
    return track.meta->codec() == CodecId::AVE_CODEC_ID_HDMV_PGS_SUBTITLE &&
           track.packet_queue.empty();
  };
  if (cluster <= first_cluster_offset_ ||
      !std::ranges::any_of(tracks_, needs_scan)) {
    return;
  }

  constexpr uint64_t kMaxPrerollBytes = 16 * 1024 * 1024;
  constexpr int64_t kMaxPrerollUs = 30'000'000;
  auto start = first_cluster_offset_;
  const auto begin = std::ranges::lower_bound(
      cues_,
      static_cast<uint64_t>(std::max<int64_t>(0, position_us - kMaxPrerollUs)),
      {}, &MkvCue::time_us);
  for (auto cue = begin; cue != cues_.end() && cue->file_pos < cluster; ++cue) {
    if (cluster - cue->file_pos <= kMaxPrerollBytes) {
      start = cue->file_pos;
      break;
    }
  }
  if (cluster - start > kMaxPrerollBytes) {
    return;
  }

  // Keep indexed replay for tracks that already had usable subtitle cues.
  std::map<size_t, decltype(MkvTrack::packet_queue)> indexed;
  for (size_t i = 0; i < tracks_.size(); ++i) {
    auto& track = tracks_[i];
    if (track.meta->codec() == CodecId::AVE_CODEC_ID_HDMV_PGS_SUBTITLE &&
        !track.packet_queue.empty()) {
      indexed.emplace(i, std::move(track.packet_queue));
    }
  }
  ResetClusterCursor(start);
  try {
    while (stream_->I_O().getFilePointer() < cluster &&
           ReadNextBlock(cluster) == OK) {
    }
  } catch (...) {
    AVE_LOG(LS_VERBOSE) << "Matroska PGS preroll scan could not read a cluster";
  }
  for (auto& [index, packets] : indexed) {
    tracks_[index].packet_queue = std::move(packets);
  }
}

MkvDemuxer::MkvTrack* MkvDemuxer::FindTrackByNumber(uint32_t track_num) {
  for (auto& track : tracks_) {
    if (track.track_num == track_num) {
      return &track;
    }
  }
  return nullptr;
}

}  // namespace media
}  // namespace ave
