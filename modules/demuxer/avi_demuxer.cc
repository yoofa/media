#include "avi_demuxer.h"

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>
#include <utility>

#include "base/byte_utils.h"
#include "media/foundation/media_mimes.h"
#include "media/subtitle/xsub.h"

namespace ave::media {
namespace {

struct Chunk {
  std::array<uint8_t, 4> id;
  off64_t content;
  off64_t end;
  off64_t next;
  bool Is(std::string_view tag) const { return std::ranges::equal(id, tag); }
};

std::optional<Chunk> ReadChunk(DataSource& source, off64_t pos, off64_t limit) {
  std::array<uint8_t, 8> header{};
  if (limit - pos < 8 ||
      !std::cmp_equal(source.ReadAt(pos, header.data(), header.size()),
                      header.size())) {
    return {};
  }
  const int64_t size = base::U32LE_AT(header.data() + 4);
  const int64_t content = pos + 8;
  if (size + (size & 1) > limit - content) {
    return {};
  }
  return Chunk{.id = {header[0], header[1], header[2], header[3]},
               .content = content,
               .end = content + size,
               .next = content + size + (size & 1)};
}

bool CheckTag(DataSource& source, off64_t at, std::string_view tag) {
  std::array<char, 4> buffer{};
  return tag.size() == buffer.size() &&
         std::cmp_equal(source.ReadAt(at, buffer.data(), buffer.size()),
                        buffer.size()) &&
         tag == std::string_view(buffer.data(), buffer.size());
}

int64_t ToUs(uint32_t units, uint32_t scale, uint32_t rate) {
  const uint64_t ticks = static_cast<uint64_t>(units) * scale;
  const uint64_t seconds = ticks / rate;
  if (seconds >= static_cast<uint64_t>(INT64_MAX) / 1'000'000) {
    return INT64_MAX;
  }
  return static_cast<int64_t>(seconds * 1'000'000 +
                              (ticks % rate) * 1'000'000 / rate);
}

struct AviSample {
  off64_t offset;
  uint32_t size;
  int64_t pts, duration;
  bool key;
};

}  // namespace

class AviDemuxer::Track final : public MediaSource {
 public:
  explicit Track(std::shared_ptr<DataSource> source)
      : source_(std::move(source)) {}

  status_t Parse(const Chunk& list) {
    std::array<uint8_t, 56> header{};
    std::vector<uint8_t> format;
    for (auto pos = list.content + 4; pos < list.end;) {
      const auto chunk = ReadChunk(*source_, pos, list.end);
      if (!chunk) {
        return ERROR_MALFORMED;
      }
      const auto size = chunk->end - chunk->content;
      if (chunk->Is("strh") && std::cmp_greater_equal(size, header.size())) {
        if (!std::cmp_equal(
                source_->ReadAt(chunk->content, header.data(), header.size()),
                header.size())) {
          return ERROR_IO;
        }
      } else if (chunk->Is("strf") && size <= 65536) {
        format.resize(static_cast<size_t>(size));
        if (source_->ReadAt(chunk->content, format.data(), format.size()) !=
            size) {
          return ERROR_IO;
        }
      }
      pos = chunk->next;
    }
    scale_ = base::U32LE_AT(header.data() + 20);
    rate_ = base::U32LE_AT(header.data() + 24);
    units_ = base::U32LE_AT(header.data() + 28);
    unit_size_ = base::U32LE_AT(header.data() + 44);
    const std::string_view type(reinterpret_cast<const char*>(header.data()),
                                4);
    const std::string_view handler(
        reinterpret_cast<const char*>(header.data() + 4), 4);
    if (!rate_ || !scale_) {
      return ERROR_UNSUPPORTED;
    }
    CodecId codec = CodecId::AVE_CODEC_ID_NONE;
    const char* mime = nullptr;
    if (type == "vids" && (handler == "DXSB" || handler == "DXSA")) {
      type_ = MediaType::SUBTITLE;
      codec = CodecId::AVE_CODEC_ID_XSUB;
      mime = "application/x-xsub";
    } else if (type == "vids" && format.size() >= 40 &&
               (handler == "FMP4" || handler == "XVID" || handler == "DX50" ||
                handler == "DIVX" || handler == "MP4V")) {
      type_ = MediaType::VIDEO;
      codec = CodecId::AVE_CODEC_ID_MPEG4;
      mime = MEDIA_MIMETYPE_VIDEO_MPEG4;
    } else if (type == "auds" && format.size() >= 16 &&
               base::U16LE_AT(format.data()) == 0x55) {
      type_ = MediaType::AUDIO;
      codec = CodecId::AVE_CODEC_ID_MP3;
      mime = MEDIA_MIMETYPE_AUDIO_MPEG;
    } else {
      return ERROR_UNSUPPORTED;
    }
    meta_ = MediaMeta::CreatePtr(type_, MediaMeta::FormatType::kTrack);
    meta_->SetMime(mime).SetCodec(codec);
    meta_->track_info()->description.codec_tag = handler;
    if (type_ == MediaType::VIDEO) {
      const auto width = base::U32LE_AT(format.data() + 4);
      const auto height = base::U32LE_AT(format.data() + 8);
      if (width == 0 || height == 0 || width > INT32_MAX ||
          height > INT32_MAX) {
        return ERROR_MALFORMED;
      }
      meta_->SetWidth(static_cast<int32_t>(width))
          .SetHeight(static_cast<int32_t>(height));
      if (format.size() > 40) {
        meta_->SetPrivateData(static_cast<uint32_t>(format.size() - 40),
                              format.data() + 40);
      }
    } else if (type_ == MediaType::AUDIO) {
      const auto channels = base::U16LE_AT(format.data() + 2);
      const auto rate = base::U32LE_AT(format.data() + 4);
      if ((channels != 1 && channels != 2) || rate == 0) {
        return ERROR_UNSUPPORTED;
      }
      meta_->SetSampleRate(rate).SetChannelLayout(
          channels == 1 ? CHANNEL_LAYOUT_MONO : CHANNEL_LAYOUT_STEREO);
    }
    return OK;
  }

  status_t AddSample(off64_t offset, uint32_t size, bool key) {
    int64_t pts = ToUs(units_, scale_, rate_);
    int64_t end = pts;
    if (type_ == MediaType::SUBTITLE) {
      std::array<uint8_t, 27> header{};
      if (size < header.size() ||
          !std::cmp_equal(source_->ReadAt(offset, header.data(), header.size()),
                          header.size())) {
        return ERROR_MALFORMED;
      }
      const auto times = XsubTimes(header);
      if (!times || (!samples_.empty() && times->first < samples_.back().pts)) {
        return ERROR_MALFORMED;
      }
      pts = times->first;
      end = times->second;
    } else {
      const uint32_t step = unit_size_ ? size / unit_size_ : 1;
      if (step > UINT32_MAX - units_) {
        return ERROR_OUT_OF_RANGE;
      }
      units_ += step;
      end = ToUs(units_, scale_, rate_);
    }
    samples_.push_back({.offset = offset,
                        .size = size,
                        .pts = pts,
                        .duration = end - pts,
                        .key = key});
    return OK;
  }

  int64_t Duration() const {
    if (samples_.empty()) {
      return 0;
    }
    return samples_.back().pts + samples_.back().duration;
  }

  status_t Start(std::shared_ptr<Message> /*params*/) override {
    cursor_ = 0;
    return OK;
  }
  status_t Stop() override { return OK; }
  std::shared_ptr<MediaMeta> GetFormat() override { return meta_; }
  status_t Read(std::shared_ptr<MediaFrame>& frame,
                const ReadOptions* options) override {
    int64_t time = 0;
    ReadOptions::SeekMode mode = ReadOptions::SEEK_PREVIOUS_SYNC;
    if (options && options->GetSeekTo(&time, &mode)) {
      Seek(time, mode);
    }
    if (cursor_ >= samples_.size()) {
      return ERROR_END_OF_STREAM;
    }
    const auto& sample = samples_[cursor_++];
    frame = MediaFrame::CreateShared(sample.size, type_);
    if (!std::cmp_equal(
            source_->ReadAt(sample.offset, frame->data(), sample.size),
            sample.size)) {
      return ERROR_IO;
    }
    auto* meta = frame->meta();
    meta->SetCodec(meta_->codec())
        .SetPts(base::Timestamp::Micros(sample.pts))
        .SetDts(base::Timestamp::Micros(sample.pts))
        .SetDuration(base::TimeDelta::Micros(sample.duration));
    if (sample.key && type_ == MediaType::VIDEO) {
      meta->SetPictureType(PictureType::I);
    }
    return OK;
  }

 private:
  void Seek(int64_t time, ReadOptions::SeekMode mode) {
    const auto next =
        std::ranges::lower_bound(samples_, time, {}, &AviSample::pts);
    auto it = next;
    if (type_ == MediaType::VIDEO && mode == ReadOptions::SEEK_NEXT_SYNC) {
      it = std::find_if(next, samples_.end(),
                        [](const auto& sample) { return sample.key; });
    } else {
      if (it != samples_.begin() && (it == samples_.end() || it->pts > time)) {
        --it;
      }
      while (it != samples_.end() && it != samples_.begin() &&
             type_ == MediaType::VIDEO && !it->key) {
        --it;
      }
    }
    cursor_ = static_cast<size_t>(it - samples_.begin());
  }

  std::shared_ptr<DataSource> source_;
  std::shared_ptr<MediaMeta> meta_;
  MediaType type_ = MediaType::UNKNOWN;
  std::vector<AviSample> samples_;
  uint32_t rate_ = 0, scale_ = 0, units_ = 0, unit_size_ = 0;
  size_t cursor_ = 0;
};

AviDemuxer::AviDemuxer(std::shared_ptr<DataSource> source)
    : Demuxer(std::move(source)) {}
AviDemuxer::~AviDemuxer() = default;

std::optional<DemuxerSniffResult> AviDemuxer::Sniff(
    const std::shared_ptr<DataSource>& source) {
  if (!source || !CheckTag(*source, 0, "RIFF") ||
      !CheckTag(*source, 8, "AVI ")) {
    return {};
  }
  return DemuxerSniffResult{MEDIA_MIMETYPE_CONTAINER_AVI};
}

std::vector<std::string> AviDemuxer::SupportedContainerMimeTypes() {
  return {MEDIA_MIMETYPE_CONTAINER_AVI};
}

status_t AviDemuxer::Init() {
  off64_t size = 0;
  if (data_source_->GetSize(&size) != OK || size < 12 || !Sniff(data_source_)) {
    return ERROR_UNSUPPORTED;
  }
  const auto riff = ReadChunk(*data_source_, 0, size);
  if (!riff || riff->end != size) {
    return ERROR_UNSUPPORTED;
  }
  std::optional<Chunk> index;
  std::optional<Chunk> movi;
  for (auto pos = riff->content + 4; pos < riff->end;) {
    const auto chunk = ReadChunk(*data_source_, pos, riff->end);
    if (!chunk) {
      return ERROR_MALFORMED;
    }
    if (chunk->Is("LIST") && chunk->end - chunk->content >= 4) {
      if (CheckTag(*data_source_, chunk->content, "hdrl")) {
        for (auto child_pos = chunk->content + 4; child_pos < chunk->end;) {
          const auto child = ReadChunk(*data_source_, child_pos, chunk->end);
          if (!child) {
            return ERROR_MALFORMED;
          }
          if (child->Is("LIST") && child->end - child->content >= 4 &&
              CheckTag(*data_source_, child->content, "strl")) {
            auto track = std::make_shared<Track>(data_source_);
            const auto result = track->Parse(*child);
            if (result != OK) {
              return result;
            }
            tracks_.push_back(std::move(track));
          }
          child_pos = child->next;
        }
      } else if (CheckTag(*data_source_, chunk->content, "movi")) {
        movi = chunk;
      }
    } else if (chunk->Is("idx1")) {
      index = chunk;
    }
    pos = chunk->next;
  }
  if (!movi || !index || tracks_.empty() ||
      index->end - index->content > 16 * 1024 * 1024 ||
      (index->end - index->content) % 16 != 0 ||
      !std::ranges::any_of(tracks_, [](const auto& track) {
        return track->GetFormat()->codec() == CodecId::AVE_CODEC_ID_XSUB;
      })) {
    return ERROR_UNSUPPORTED;
  }

  std::vector<uint8_t> entries(
      static_cast<size_t>(index->end - index->content));
  if (!std::cmp_equal(
          data_source_->ReadAt(index->content, entries.data(), entries.size()),
          entries.size())) {
    return ERROR_IO;
  }
  for (size_t i = 0; i < entries.size(); i += 16) {
    const auto* entry = entries.data() + i;
    if (entry[0] < '0' || entry[0] > '9' || entry[1] < '0' || entry[1] > '9') {
      continue;
    }
    const size_t stream = (entry[0] - '0') * 10U + entry[1] - '0';
    if (stream >= tracks_.size()) {
      return ERROR_MALFORMED;
    }
    const auto length = base::U32LE_AT(entry + 12);
    const off64_t offset = movi->content + base::U32LE_AT(entry + 8) + 8;
    if (offset > movi->end || length > movi->end - offset ||
        length > 16 * 1024 * 1024) {
      return ERROR_MALFORMED;
    }
    if (length > 0) {
      const auto result = tracks_[stream]->AddSample(
          offset, length, (base::U32LE_AT(entry + 4) & 16) != 0);
      if (result != OK) {
        return result;
      }
    }
  }
  int64_t duration = 0;
  for (const auto& track : tracks_) {
    duration = std::max(duration, track->Duration());
    track->GetFormat()->SetDuration(base::TimeDelta::Micros(track->Duration()));
  }
  format_ =
      MediaMeta::CreatePtr(MediaType::UNKNOWN, MediaMeta::FormatType::kTrack);
  format_->SetMime(MEDIA_MIMETYPE_CONTAINER_AVI)
      .SetDuration(base::TimeDelta::Micros(duration));
  return OK;
}

const char* AviDemuxer::name() {
  return "AviDemuxer";
}
status_t AviDemuxer::GetFormat(std::shared_ptr<MediaMeta>& format) {
  format = format_;
  return format ? OK : NO_INIT;
}
size_t AviDemuxer::GetTrackCount() {
  return tracks_.size();
}
status_t AviDemuxer::GetTrackFormat(std::shared_ptr<MediaMeta>& format,
                                    size_t index) {
  if (index >= tracks_.size()) {
    return BAD_VALUE;
  }
  format = tracks_[index]->GetFormat();
  return OK;
}
std::shared_ptr<MediaSource> AviDemuxer::GetTrack(size_t index) {
  return index < tracks_.size() ? tracks_[index] : nullptr;
}

}  // namespace ave::media
