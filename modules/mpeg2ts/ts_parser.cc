/*
 * ts_parser.cc
 * Copyright (C) 2025 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 *
 * Ported from Android MPEG2-TS module (ATSParser)
 * Original Copyright (C) 2010 The Android Open Source Project
 */

#include "ts_parser.h"

#include <deque>

#include <cstring>
#include <utility>

#include "base/ave_config.h"
#include "base/logging.h"
#include "es_queue.h"
#include "foundation/bit_reader.h"
#include "foundation/buffer.h"
#include "foundation/media_defs.h"
#include "foundation/media_frame.h"
#include "foundation/media_meta.h"
#include "foundation/message.h"
#include "media/subtitle/cea_caption.h"
#include "packet_source.h"

namespace ave {
namespace media {
namespace mpeg2ts {

static const size_t kTSPacketSize = 188;

namespace {

constexpr uint8_t kDescriptorIso639Language = 0x0A;
constexpr uint8_t kAudioTypeUndefined = 0x00;
constexpr uint8_t kAudioTypeVisualImpairedCommentary = 0x03;

std::shared_ptr<MediaMeta> ParseSubtitleDescriptor(const uint8_t* data,
                                                   size_t size) {
  while (size >= 2 && size_t{2} + data[1] <= size) {
    const auto tag = data[0];
    const auto length = data[1];
    const auto* entry = data + 2;
    if ((tag == 0x59 && length >= 8) || (tag == 0x56 && length >= 5)) {
      auto format = MediaMeta::CreatePtr(MediaType::SUBTITLE,
                                         MediaMeta::FormatType::kTrack);
      auto& description = format->track_info()->description;
      if (tag == 0x59) {
        format->SetMime("application/dvbsubs")
            .SetCodec(CodecId::AVE_CODEC_ID_DVB_SUBTITLE);
        format->SetPrivateData(4, entry + 4);
      } else {
        const auto service = entry[3] >> 3;
        const auto magazine = entry[3] & 7U;
        if ((service != 2 && service != 5) || (entry[4] >> 4) > 9 ||
            (entry[4] & 15) > 9) {
          size -= 2U + length;
          data += 2U + length;
          continue;
        }
        const unsigned page = (magazine == 0 ? 8 : magazine) * 100 +
                              (entry[4] >> 4) * 10U + (entry[4] & 15);
        format->SetMime("application/teletext")
            .SetCodec(CodecId::AVE_CODEC_ID_DVB_TELETEXT);
        description.id = page;
      }
      description.language.assign(reinterpret_cast<const char*>(entry), 3);
      return format;
    }
    size -= 2U + length;
    data += 2U + length;
  }
  return {};
}

uint8_t ParseIso639AudioType(const uint8_t* data, size_t size) {
  size_t offset = 0;
  while (offset + 2 <= size) {
    const uint8_t tag = data[offset];
    const size_t descriptor_length = data[offset + 1];
    offset += 2;

    if (offset + descriptor_length > size) {
      break;
    }

    if (tag == kDescriptorIso639Language && descriptor_length >= 4) {
      const size_t entry_count = descriptor_length / 4;
      for (size_t i = 0; i < entry_count; ++i) {
        const uint8_t audio_type = data[offset + i * 4 + 3];
        if (audio_type != kAudioTypeUndefined) {
          return audio_type;
        }
      }
    }

    offset += descriptor_length;
  }

  return kAudioTypeUndefined;
}

}  // namespace

// Internal classes
class TSParser::PSISection {
 public:
  PSISection() : skip_bytes_(0) {}

  status_t Append(const void* data, size_t size) {
    if (!buffer_) {
      buffer_ = std::make_shared<Buffer>(size);
      memcpy(buffer_->data(), data, size);
      buffer_->setRange(0, size);
    } else {
      size_t new_size = buffer_->size() + size;
      if (new_size > buffer_->capacity()) {
        auto new_buffer = std::make_shared<Buffer>(new_size);
        memcpy(new_buffer->data(), buffer_->data(), buffer_->size());
        buffer_ = new_buffer;
      }
      memcpy(buffer_->data() + buffer_->size(), data, size);
      buffer_->setRange(0, new_size);
    }
    return OK;
  }

  void SetSkipBytes(uint8_t skip) { skip_bytes_ = skip; }

  void Clear() {
    if (buffer_) {
      buffer_->setRange(0, 0);
    }
  }

  bool IsComplete() const {
    if (!buffer_ || buffer_->size() < 3) {
      return false;
    }

    unsigned section_length =
        (((buffer_->data()[1] & 0x0f) << 8) | buffer_->data()[2]);
    return buffer_->size() >= section_length + 3;
  }

  bool IsEmpty() const { return !buffer_ || buffer_->size() == 0; }

  const uint8_t* Data() const { return buffer_ ? buffer_->data() : nullptr; }

  size_t Size() const { return buffer_ ? buffer_->size() : 0; }

 private:
  std::shared_ptr<Buffer> buffer_;
  uint8_t skip_bytes_;
};

class TSParser::Stream {
 public:
  Stream(TSParser* parser, unsigned pid, unsigned stream_type)
      : parser_(parser),
        elementary_pid_(pid),
        stream_type_(stream_type),
        audio_type_(kAudioTypeUndefined),
        expected_continuity_counter_(-1),
        payload_started_(false),
        eos_reached_(false) {
    // Create appropriate ES queue based on stream type
    ESQueue::Mode mode = ESQueue::Mode::INVALID;

    switch (stream_type) {
      case STREAMTYPE_H264:
        mode = ESQueue::Mode::H264;
        break;
      case STREAMTYPE_H265:
        mode = ESQueue::Mode::HEVC;
        break;
      case STREAMTYPE_MPEG2_AUDIO_ADTS:
        mode = ESQueue::Mode::AAC;
        break;
      case STREAMTYPE_MPEG4_AUDIO_LATM:
        mode = ESQueue::Mode::LATM;
        break;
      case STREAMTYPE_AC3:
        mode = ESQueue::Mode::AC3;
        break;
      case STREAMTYPE_EAC3:
        mode = ESQueue::Mode::EAC3;
        break;
      case STREAMTYPE_MPEG1_AUDIO:
      case STREAMTYPE_MPEG2_AUDIO:
        mode = ESQueue::Mode::MPEG_AUDIO;
        break;
      case STREAMTYPE_MPEG1_VIDEO:
      case STREAMTYPE_MPEG2_VIDEO:
        mode = ESQueue::Mode::MPEG_VIDEO;
        break;
      case STREAMTYPE_MPEG4_VIDEO:
        mode = ESQueue::Mode::MPEG4_VIDEO;
        break;
      default:
        AVE_LOG(LS_WARNING) << "Unsupported stream type: " << stream_type;
        break;
    }

    if (mode != ESQueue::Mode::INVALID) {
      queue_ = std::make_unique<ESQueue>(mode);
    }

    // Create source
    auto meta =
        MediaMeta::CreatePtr(IsVideo() ? MediaType::VIDEO : MediaType::AUDIO,
                             MediaMeta::FormatType::kTrack);
    source_ = std::make_shared<PacketSource>(meta);
  }

  void SetSubtitleFormat(std::shared_ptr<MediaMeta> format) {
    source_->SetFormat(std::move(format));
    is_subtitle_ = true;
  }

  void AppendSubtitleSources(
      std::vector<std::shared_ptr<PacketSource>>& output) {
    if (is_subtitle_) {
      output.push_back(source_);
    }
    for (const auto& [service, source] : captions_) {
      output.push_back(source);
    }
  }

  unsigned Type() const { return stream_type_; }
  unsigned Pid() const { return elementary_pid_; }
  uint8_t audio_type() const { return audio_type_; }

  std::shared_ptr<PacketSource> GetSource() { return source_; }

  void SetAudioType(uint8_t audio_type) { audio_type_ = audio_type; }

  bool IsVideo() const {
    return stream_type_ == STREAMTYPE_H264 || stream_type_ == STREAMTYPE_H265 ||
           stream_type_ == STREAMTYPE_MPEG1_VIDEO ||
           stream_type_ == STREAMTYPE_MPEG2_VIDEO ||
           stream_type_ == STREAMTYPE_MPEG4_VIDEO;
  }

  bool IsAudio() const {
    return stream_type_ == STREAMTYPE_MPEG1_AUDIO ||
           stream_type_ == STREAMTYPE_MPEG2_AUDIO ||
           stream_type_ == STREAMTYPE_MPEG2_AUDIO_ADTS ||
           stream_type_ == STREAMTYPE_MPEG4_AUDIO_LATM ||
           stream_type_ == STREAMTYPE_AC3 || stream_type_ == STREAMTYPE_EAC3;
  }

  status_t Parse(unsigned continuity_counter,
                 unsigned payload_unit_start_indicator,
                 BitReader* br,
                 TSParser::SyncEvent* event) {
    if (expected_continuity_counter_ >= 0 &&
        std::cmp_not_equal(expected_continuity_counter_, continuity_counter)) {
      AVE_LOG(LS_VERBOSE) << "Discontinuity on stream PID " << elementary_pid_;
      payload_started_ = false;
      caption_probe_.ResetPacket();
      caption_history_.clear();
      if (pes_buffer_) {
        pes_buffer_->setRange(0, 0);
      }
      expected_continuity_counter_ = -1;
    }

    expected_continuity_counter_ =
        static_cast<int32_t>((continuity_counter + 1) & 0x0f);

    if (payload_unit_start_indicator) {
      // A PES normally spans several TS packets. Do not pass individual TS
      // payloads to ESQueue: continuation payloads have neither a PES header
      // nor a timestamp, so doing so corrupts elementary-stream AU boundaries
      // (especially AAC). This mirrors ATSParser::Stream::parse in AOSP.
      if (payload_started_) {
        const status_t err = Flush(event);
        if (err != OK) {
          AVE_LOG(LS_VERBOSE) << "Discarding malformed PES on stream PID "
                              << elementary_pid_ << ", err=" << err;
        }
      }
      payload_started_ = true;
    }

    if (!payload_started_) {
      return OK;
    }

    size_t payload_size = br->numBitsLeft() / 8;
    if (payload_size == 0) {
      return OK;
    }

    if (!pes_buffer_) {
      pes_buffer_ = std::make_shared<Buffer>(payload_size);
      pes_buffer_->setRange(0, 0);
    }

    const size_t buffered_size = pes_buffer_->size();
    const size_t required_size = buffered_size + payload_size;
    if (required_size > pes_buffer_->capacity()) {
      pes_buffer_->ensureCapacity(required_size, true);
    }
    memcpy(pes_buffer_->data() + buffered_size, br->data(), payload_size);
    pes_buffer_->setRange(0, required_size);

    return OK;
  }

  void SignalDiscontinuity(DiscontinuityType type,
                           std::shared_ptr<Message> extra) {
    payload_started_ = false;
    expected_continuity_counter_ = -1;
    caption_probe_.ResetPacket();
    caption_history_.clear();
    if (pes_buffer_) {
      pes_buffer_->setRange(0, 0);
    }

    if (source_) {
      source_->QueueDiscontinuity(type, extra, false);
    }
    for (const auto& [service, source] : captions_) {
      source->QueueDiscontinuity(type, extra, false);
    }
  }

  void SignalEOS(status_t final_result) {
    if (queue_) {
      Flush(nullptr);
      queue_->SignalEOS();
      DrainAccessUnits(true, nullptr);
    }

    if (source_) {
      source_->SignalEOS(final_result);
    }

    for (const auto& [service, source] : captions_) {
      source->SignalEOS(final_result);
    }
    eos_reached_ = true;
  }

 private:
  TSParser* parser_;
  bool is_subtitle_ = false;
  CeaServiceProbe caption_probe_;
  std::deque<std::shared_ptr<MediaFrame>> caption_history_;
  std::map<unsigned, std::shared_ptr<PacketSource>> captions_;
  unsigned elementary_pid_;
  unsigned stream_type_;
  uint8_t audio_type_;
  int32_t expected_continuity_counter_;

  std::shared_ptr<PacketSource> source_;
  bool payload_started_;
  bool eos_reached_;
  std::unique_ptr<ESQueue> queue_;
  std::shared_ptr<Buffer> pes_buffer_;

  status_t ParsePES(BitReader* br, TSParser::SyncEvent* event) {
    if (br->numBitsLeft() < 3 * 8) {
      return ERROR_MALFORMED;
    }

    uint32_t packet_start_code_prefix = br->getBits(24);
    if (packet_start_code_prefix != 1) {
      AVE_LOG(LS_VERBOSE) << "Not a valid PES start code";
      return ERROR_MALFORMED;
    }

    if (br->numBitsLeft() < (8 + 16 + 8 + 8) * 8) {
      return ERROR_MALFORMED;
    }

    br->skipBits(8);  // stream_id
    unsigned pes_packet_length = br->getBits(16);
    (void)pes_packet_length;

    if (br->numBitsLeft() < 16) {
      return ERROR_MALFORMED;
    }

    uint32_t marker_bits = br->getBits(2);
    if (marker_bits != 2) {
      return ERROR_MALFORMED;
    }

    br->skipBits(2);  // PES_scrambling_control
    br->skipBits(1);  // PES_priority
    br->skipBits(1);  // data_alignment_indicator
    br->skipBits(1);  // copyright
    br->skipBits(1);  // original_or_copy

    unsigned pts_dts_flags = br->getBits(2);
    br->skipBits(6);  // other flags

    unsigned pes_header_data_length = br->getBits(8);

    uint64_t pts = 0;
    if (pts_dts_flags == 2 || pts_dts_flags == 3) {
      if (br->numBitsLeft() < 40) {
        return ERROR_MALFORMED;
      }

      br->skipBits(4);  // '0010' or '0011'
      uint64_t pts_32_30 = br->getBits(3);
      br->skipBits(1);  // marker_bit
      uint64_t pts_29_15 = br->getBits(15);
      br->skipBits(1);  // marker_bit
      uint64_t pts_14_0 = br->getBits(15);
      br->skipBits(1);  // marker_bit

      pts = (pts_32_30 << 30) | (pts_29_15 << 15) | pts_14_0;

      if (pts_dts_flags == 3) {
        if (br->numBitsLeft() < 40) {
          return ERROR_MALFORMED;
        }
        // Parse DTS similarly
        br->skipBits(40);
      }
    }

    // Skip remaining PES header
    size_t remaining_header = pes_header_data_length;
    if (pts_dts_flags == 2) {
      remaining_header -= 5;
    } else if (pts_dts_flags == 3) {
      remaining_header -= 10;
    }

    if (br->numBitsLeft() < remaining_header * 8) {
      return ERROR_MALFORMED;
    }
    br->skipBits(remaining_header * 8);

    // Now we have the payload
    size_t payload_size = br->numBitsLeft() / 8;
    if (payload_size == 0) {
      return OK;
    }

    const uint8_t* data_ptr = br->data();

    if (queue_ || is_subtitle_) {
      int64_t time_us = -1;
      if (pts_dts_flags == 2 || pts_dts_flags == 3) {
        // Convert 90kHz PTS to microseconds
        time_us = static_cast<int64_t>((pts * 1000000ULL) / 90000);
        if (parser_ != nullptr &&
            (parser_->flags_ & TS_TIMESTAMPS_ARE_ABSOLUTE) == 0) {
          if (!parser_->time_offset_valid_) {
            parser_->absolute_time_anchor_us_ = time_us;
            parser_->time_offset_us_ = -time_us;
            parser_->time_offset_valid_ = true;
          }
          time_us += parser_->time_offset_us_;
          if (time_us < 0) {
            time_us = 0;
          }
        }
        AVE_LOG_IF(LS_INFO,
                   base::AveConfig::GetInstance().demuxer_logs_enabled())
            << "TS PES: pid=" << elementary_pid_ << " raw_pts=" << pts
            << " time_us=" << time_us << " flags=" << pts_dts_flags;
      }

      if (is_subtitle_) {
        if (time_us >= 0 && payload_size <= 65536) {
          auto frame =
              MediaFrame::CreateShared(payload_size, MediaType::SUBTITLE);
          std::memcpy(frame->data(), data_ptr, payload_size);
          frame->meta()
              ->SetPts(base::Timestamp::Micros(time_us))
              .SetCodec(source_->GetFormat()->codec());
          status_t result = OK;
          if (source_->GetAvailableBufferCount(&result) >= 256) {
            std::shared_ptr<MediaFrame> discarded;
            source_->DequeueAccessUnit(discarded);
          }
          source_->QueueAccessUnit(std::move(frame));
        }
      } else {
        queue_->AppendData(data_ptr, payload_size, time_us);
        DrainAccessUnits(false, event);
      }
    }

    return OK;
  }

  status_t Flush(TSParser::SyncEvent* event) {
    if (!pes_buffer_ || pes_buffer_->size() == 0) {
      return OK;
    }

    BitReader br(pes_buffer_->data(), pes_buffer_->size());
    const status_t err = ParsePES(&br, event);
    pes_buffer_->setRange(0, 0);
    return err;
  }

  void ExtractCaptions(const MediaFrame& video) {
    const auto pts = video.meta()->pts();
    if (!pts.IsFinite() || pts.us() < 0 || !video.data()) {
      return;
    }
    const auto codec =
        stream_type_ == STREAMTYPE_H264   ? CodecId::AVE_CODEC_ID_H264
        : stream_type_ == STREAMTYPE_H265 ? CodecId::AVE_CODEC_ID_HEVC
                                          : CodecId::AVE_CODEC_ID_NONE;
    auto bytes = ExtractCeaCaptions({video.data(), video.size()}, codec);
    for (const auto& service : caption_probe_.Parse(bytes)) {
      auto format = MediaMeta::CreatePtr(MediaType::SUBTITLE,
                                         MediaMeta::FormatType::kTrack);
      format->SetMime(service.digital ? "text/cea-708" : "text/cea-608")
          .SetCodec(service.digital ? CodecId::AVE_CODEC_ID_EIA_708
                                    : CodecId::AVE_CODEC_ID_EIA_608);
      auto& description = format->track_info()->description;
      description.id = service.number;
      description.title =
          (service.digital ? "SERVICE" : "CC") + std::to_string(service.number);
      auto source = std::make_shared<PacketSource>(format);
      for (const auto& packet : caption_history_) {
        source->QueueAccessUnit(packet);
      }
      captions_.emplace(service.number + (service.digital ? 256U : 0U),
                        std::move(source));
    }
    bool has_data = false;
    for (size_t i = 0; i + 2 < bytes.size(); i += 3) {
      if ((bytes[i] & 3) >= 2 || ((bytes[i + 1] | bytes[i + 2]) & 127) != 0) {
        has_data = true;
        break;
      }
    }
    if (has_data) {
      auto frame = MediaFrame::CreateSharedAsCopy(bytes.data(), bytes.size(),
                                                  MediaType::SUBTITLE);
      frame->meta()->SetPts(pts);
      caption_history_.push_back(frame);
      constexpr size_t kCeaProbeHistory = 128;
      if (caption_history_.size() > kCeaProbeHistory) {
        caption_history_.pop_front();
      }
      for (const auto& [service, source] : captions_) {
        status_t result = OK;
        if (source->GetAvailableBufferCount(&result) >= 4096) {
          std::shared_ptr<MediaFrame> discarded;
          source->DequeueAccessUnit(discarded);
        }
        source->QueueAccessUnit(frame);
      }
    }
  }

  void DrainAccessUnits(bool flush, TSParser::SyncEvent* event) {
    if (!queue_) {
      return;
    }

    auto access_unit = queue_->DequeueAccessUnit(flush);
    while (access_unit) {
      auto format = queue_->GetFormat();
      if (format) {
        source_->SetFormat(format);
      }
      if (!IsVideo() || format) {
        if (IsVideo() && (parser_->flags_ & DISCOVER_CEA_CAPTIONS) != 0) {
          ExtractCaptions(*access_unit);
        }
        source_->QueueAccessUnit(access_unit);
      }

      if (event && !event->HasReturnedData() && (!IsVideo() || format)) {
        const int64_t au_time_us = access_unit->meta()->pts().us_or(-1);
        if (au_time_us >= 0) {
          event->Init(0, source_, au_time_us,
                      IsVideo() ? SourceType::VIDEO : SourceType::AUDIO);
        }
      }

      access_unit = queue_->DequeueAccessUnit(flush);
    }
  }
};

class TSParser::Program {
 public:
  Program(TSParser* parser, unsigned program_map_pid)
      : parser_(parser), program_map_pid_(program_map_pid) {}

  bool ParsePSISection(unsigned pid,
                       unsigned payload_unit_start_indicator,
                       BitReader* br,
                       status_t* err) {
    *err = OK;

    if (pid == program_map_pid_) {
      if (payload_unit_start_indicator) {
        if (br->numBitsLeft() < 8) {
          *err = ERROR_MALFORMED;
          return true;
        }
        unsigned skip = br->getBits(8);
        if (br->numBitsLeft() < skip * 8) {
          *err = ERROR_MALFORMED;
          return true;
        }
        br->skipBits(skip * 8);
      }
      *err = ParseProgramMap(br);
      return true;
    }

    return false;
  }

  bool ParsePID(unsigned pid,
                unsigned continuity_counter,
                unsigned payload_unit_start_indicator,
                unsigned /*transport_scrambling_control*/,
                unsigned /*random_access_indicator*/,
                BitReader* br,
                status_t* err,
                TSParser::SyncEvent* event) {
    *err = OK;

    auto it = streams_.find(pid);
    if (it == streams_.end()) {
      return false;
    }

    *err = it->second->Parse(continuity_counter, payload_unit_start_indicator,
                             br, event);
    return true;
  }

  void SignalDiscontinuity(DiscontinuityType type,
                           std::shared_ptr<Message> extra) {
    for (auto& pair : streams_) {
      pair.second->SignalDiscontinuity(type, extra);
    }
  }

  void SignalEOS(status_t final_result) {
    for (auto& pair : streams_) {
      pair.second->SignalEOS(final_result);
    }
  }

  std::shared_ptr<PacketSource> GetSource(TSParser::SourceType type) {
    std::shared_ptr<PacketSource> best_source;
    int best_priority = 4;
    for (auto& pair : streams_) {
      const bool matches =
          (type == TSParser::VIDEO && pair.second->IsVideo()) ||
          (type == TSParser::AUDIO && pair.second->IsAudio());
      if (!matches) {
        continue;
      }

      auto source = pair.second->GetSource();
      auto format = source ? source->GetFormat() : nullptr;
      const bool is_ready = format && !format->mime().empty();

      int priority = 3;
      if (type == TSParser::VIDEO) {
        priority = is_ready ? 0 : 1;
      } else {
        const bool is_visual_impaired =
            pair.second->audio_type() == kAudioTypeVisualImpairedCommentary;
        if (is_ready) {
          priority = is_visual_impaired ? 2 : 0;
        } else {
          priority = is_visual_impaired ? 3 : 1;
        }
      }

      if (priority < best_priority) {
        best_priority = priority;
        best_source = source;
      }
    }
    return best_source;
  }

  void AppendSubtitleSources(
      std::vector<std::shared_ptr<PacketSource>>& output) {
    for (const auto& [pid, stream] : streams_) {
      stream->AppendSubtitleSources(output);
    }
  }

  bool HasSource(TSParser::SourceType type) const {
    for (const auto& pair : streams_) {
      if ((type == TSParser::VIDEO && pair.second->IsVideo()) ||
          (type == TSParser::AUDIO && pair.second->IsAudio())) {
        return true;
      }
    }
    return false;
  }

 private:
  TSParser* parser_;
  unsigned program_map_pid_;
  std::map<unsigned, std::shared_ptr<Stream>> streams_;

  status_t ParseProgramMap(BitReader* br) {
    // Simplified PMT parsing
    if (br->numBitsLeft() < 8 * 8) {
      return ERROR_MALFORMED;
    }

    br->skipBits(8);  // table_id
    br->skipBits(4);  // various flags
    unsigned section_length = br->getBits(12);

    if (br->numBitsLeft() < section_length * 8) {
      return ERROR_MALFORMED;
    }

    br->skipBits(16);  // program_number
    br->skipBits(2);   // reserved
    br->skipBits(5);   // version_number
    br->skipBits(1);   // current_next_indicator
    br->skipBits(8);   // section_number
    br->skipBits(8);   // last_section_number

    br->skipBits(3);   // reserved
    br->skipBits(13);  // PCR_PID

    br->skipBits(4);  // reserved
    unsigned program_info_length = br->getBits(12);
    br->skipBits(program_info_length * 8);  // skip program info

    // Parse stream info
    size_t info_bytes_remaining = section_length - 9 - program_info_length - 4;

    while (info_bytes_remaining >= 5) {
      if (br->numBitsLeft() < 40) {
        return ERROR_MALFORMED;
      }

      unsigned stream_type = br->getBits(8);
      br->skipBits(3);  // reserved
      unsigned elementary_pid = br->getBits(13);
      br->skipBits(4);  // reserved
      unsigned es_info_length = br->getBits(12);

      if (br->numBitsLeft() < es_info_length * 8) {
        return ERROR_MALFORMED;
      }

      const uint8_t* es_info_data = br->data();
      const uint8_t audio_type =
          ParseIso639AudioType(es_info_data, es_info_length);
      br->skipBits(es_info_length * 8);

      // Create stream if not exists
      auto it = streams_.find(elementary_pid);
      if (it == streams_.end()) {
        auto stream =
            std::make_shared<Stream>(parser_, elementary_pid, stream_type);
        stream->SetAudioType(audio_type);
        if (stream_type == 0x06) {
          if (auto subtitle =
                  ParseSubtitleDescriptor(es_info_data, es_info_length)) {
            stream->SetSubtitleFormat(std::move(subtitle));
          }
        }
        streams_[elementary_pid] = stream;
        AVE_LOG(LS_INFO) << "Found stream: PID=" << elementary_pid
                         << " type=" << stream_type
                         << " audio_type=" << static_cast<int>(audio_type);
      } else {
        it->second->SetAudioType(audio_type);
      }

      info_bytes_remaining -= 5 + es_info_length;
    }

    return OK;
  }
};

// TSParser implementation
TSParser::SyncEvent::SyncEvent(int64_t offset)
    : has_returned_data_(false),
      offset_(offset),
      time_us_(0),
      type_(NUM_SOURCE_TYPES) {}

void TSParser::SyncEvent::Init(int64_t offset,
                               std::shared_ptr<PacketSource> source,
                               int64_t time_us,
                               SourceType type) {
  has_returned_data_ = true;
  offset_ = offset;
  media_source_ = source;
  time_us_ = time_us;
  type_ = type;
}

void TSParser::SyncEvent::Reset() {
  has_returned_data_ = false;
}

TSParser::TSParser(uint32_t flags)
    : flags_(flags),
      absolute_time_anchor_us_(0),
      time_offset_valid_(false),
      time_offset_us_(0),
      last_recovered_pts_(0),
      num_ts_packets_parsed_(0),
      pcr_{0, 0},
      pcr_bytes_{0, 0},
      system_time_us_{0, 0},
      num_pcrs_(0) {}

TSParser::~TSParser() = default;

status_t TSParser::FeedTSPacket(const void* data,
                                size_t size,
                                SyncEvent* event) {
  if (size != kTSPacketSize) {
    AVE_LOG(LS_ERROR) << "Invalid TS packet size: " << size;
    return ERROR_MALFORMED;
  }

  BitReader br(static_cast<const uint8_t*>(data), kTSPacketSize);
  return ParseTS(&br, event);
}

status_t TSParser::ParseTS(BitReader* br, SyncEvent* event) {
  if (br->getBits(8) != 0x47) {
    AVE_LOG(LS_ERROR) << "TS sync byte not found";
    return ERROR_MALFORMED;
  }

  if (br->numBitsLeft() < 3 + 1 + 1 + 13 + 2 + 2 + 4) {
    return ERROR_MALFORMED;
  }

  br->skipBits(1);  // transport_error_indicator
  unsigned payload_unit_start_indicator = br->getBits(1);
  br->skipBits(1);  // transport_priority

  unsigned pid = br->getBits(13);

  unsigned transport_scrambling_control = br->getBits(2);
  unsigned adaptation_field_control = br->getBits(2);
  unsigned continuity_counter = br->getBits(4);

  unsigned random_access_indicator = 0;
  if (adaptation_field_control == 2 || adaptation_field_control == 3) {
    status_t err = ParseAdaptationField(br, pid, &random_access_indicator);
    if (err != OK) {
      return err;
    }
  }

  status_t err = OK;

  if (adaptation_field_control == 1 || adaptation_field_control == 3) {
    err =
        ParsePID(br, pid, continuity_counter, payload_unit_start_indicator,
                 transport_scrambling_control, random_access_indicator, event);
  }

  ++num_ts_packets_parsed_;

  return err;
}

status_t TSParser::ParsePID(BitReader* br,
                            unsigned pid,
                            unsigned continuity_counter,
                            unsigned payload_unit_start_indicator,
                            unsigned transport_scrambling_control,
                            unsigned random_access_indicator,
                            SyncEvent* event) {
  if (pid == 0) {
    // PAT
    if (payload_unit_start_indicator) {
      unsigned skip = br->getBits(8);
      br->skipBits(skip * 8);
    }
    ParseProgramAssociationTable(br);
    return OK;
  }

  // Check if this is a PMT or stream PID
  status_t err = OK;
  for (auto& program : programs_) {
    if (program->ParsePSISection(pid, payload_unit_start_indicator, br, &err)) {
      return err;
    }

    if (program->ParsePID(pid, continuity_counter, payload_unit_start_indicator,
                          transport_scrambling_control, random_access_indicator,
                          br, &err, event)) {
      return err;
    }
  }

  return OK;
}

void TSParser::ParseProgramAssociationTable(BitReader* br) {
  if (br->numBitsLeft() < 8 * 8) {
    return;
  }

  br->skipBits(8);  // table_id
  br->skipBits(4);  // section_syntax_indicator, '0', reserved
  unsigned section_length = br->getBits(12);

  if (br->numBitsLeft() < section_length * 8) {
    return;
  }

  br->skipBits(16);  // transport_stream_id
  br->skipBits(2);   // reserved
  br->skipBits(5);   // version_number
  br->skipBits(1);   // current_next_indicator
  br->skipBits(8);   // section_number
  br->skipBits(8);   // last_section_number

  size_t num_program_bytes = section_length - 5 - 4;  // 4 for CRC

  while (num_program_bytes >= 4) {
    unsigned program_number = br->getBits(16);
    br->skipBits(3);  // reserved
    unsigned program_map_pid = br->getBits(13);

    if (program_number != 0) {
      // Check if we already have this program
      bool found = false;
      for (auto& program : programs_) {
        if (program->HasSource(VIDEO) || program->HasSource(AUDIO)) {
          found = true;
          break;
        }
      }

      if (!found) {
        auto program = std::make_shared<Program>(this, program_map_pid);
        programs_.push_back(program);
        AVE_LOG(LS_INFO) << "Found program " << program_number
                         << " with PMT PID " << program_map_pid;
      }
    }

    num_program_bytes -= 4;
  }
}

status_t TSParser::ParseAdaptationField(BitReader* br,
                                        unsigned /*pid*/,
                                        unsigned* random_access_indicator) {
  *random_access_indicator = 0;

  if (br->numBitsLeft() < 8) {
    return ERROR_MALFORMED;
  }

  unsigned adaptation_field_length = br->getBits(8);

  if (adaptation_field_length > 0) {
    if (br->numBitsLeft() < 8) {
      return ERROR_MALFORMED;
    }

    br->skipBits(1);  // discontinuity_indicator
    *random_access_indicator = br->getBits(1);
    br->skipBits(6);  // other flags

    // Skip rest of adaptation field
    size_t remaining = adaptation_field_length - 1;
    if (br->numBitsLeft() < remaining * 8) {
      return ERROR_MALFORMED;
    }
    br->skipBits(remaining * 8);
  }

  return OK;
}

void TSParser::SignalDiscontinuity(DiscontinuityType type,
                                   std::shared_ptr<Message> extra) {
  for (auto& program : programs_) {
    program->SignalDiscontinuity(type, extra);
  }
}

void TSParser::SignalEOS(status_t final_result) {
  for (auto& program : programs_) {
    program->SignalEOS(final_result);
  }
}

std::vector<std::shared_ptr<PacketSource>> TSParser::GetSubtitleSources() {
  std::vector<std::shared_ptr<PacketSource>> sources;
  for (const auto& program : programs_) {
    program->AppendSubtitleSources(sources);
  }
  return sources;
}

std::shared_ptr<PacketSource> TSParser::GetSource(SourceType type) {
  for (auto& program : programs_) {
    auto source = program->GetSource(type);
    if (source) {
      return source;
    }
  }
  return nullptr;
}

bool TSParser::HasSource(SourceType type) const {
  for (const auto& program : programs_) {
    if (program->HasSource(type)) {
      return true;
    }
  }
  return false;
}

bool TSParser::PTSTimeDeltaEstablished() {
  return time_offset_valid_;
}

int64_t TSParser::GetFirstPTSTimeUs() {
  return time_offset_valid_ ? absolute_time_anchor_us_ : 0;
}

void TSParser::UpdatePCR(unsigned pid,
                         uint64_t pcr,
                         uint64_t byte_offset_from_start) {
  // PCR handling - simplified
}

}  // namespace mpeg2ts
}  // namespace media
}  // namespace ave
