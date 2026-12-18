/*
 * fragmented_mp4_parser.cc
 * Copyright (C) 2026 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "fragmented_mp4_parser.h"

#include <algorithm>
#include <bit>
#include <iterator>
#include <limits>
#include <span>
#include <utility>
#include <vector>

#include "base/byte_utils.h"
#include "box_types.h"
#include "media/foundation/media_errors.h"

namespace ave::isobmff {
namespace {

using media::ERROR_IO;
using media::ERROR_MALFORMED;
using media::ERROR_UNSUPPORTED;

class BoxWords {
 public:
  explicit BoxWords(std::span<const uint8_t> bytes) : bytes_(bytes) {}

  bool ReadUInt32(uint32_t* value) {
    if (bytes_.size() < 4) {
      return false;
    }
    *value = base::U32_AT(bytes_.data());
    bytes_ = bytes_.subspan(4);
    return true;
  }

  bool ReadUInt64(uint64_t* value) {
    if (bytes_.size() < 8) {
      return false;
    }
    *value = base::U64_AT(bytes_.data());
    bytes_ = bytes_.subspan(8);
    return true;
  }

 private:
  std::span<const uint8_t> bytes_;
};

template <typename Visitor>
status_t VisitChildren(DataSourceBase* source,
                       const BoxHeader& parent,
                       Visitor visit) {
  const off64_t end = parent.offset + parent.size;
  for (off64_t offset = parent.data_offset(); offset < end;) {
    BoxHeader child{};
    if (end - offset < 8 || ReadBoxHeader(source, offset, &child) != OK ||
        child.size > end - offset) {
      return ERROR_MALFORMED;
    }
    const status_t err = visit(child);
    if (err != OK) {
      return err;
    }
    offset += child.size;
  }
  return OK;
}

bool ReadPayload(DataSourceBase* source,
                 const BoxHeader& box,
                 std::vector<uint8_t>& bytes) {
  bytes.resize(static_cast<size_t>(box.data_size()));
  return source->ReadAt(box.data_offset(), bytes.data(), bytes.size()) ==
         box.data_size();
}

int64_t TicksToUs(int64_t ticks, uint32_t timescale) {
  return ticks / timescale * 1'000'000 +
         ticks % timescale * 1'000'000 / timescale;
}

status_t IndexRun(DataSourceBase* source,
                  const BoxHeader& trun,
                  off64_t file_size,
                  off64_t base,
                  uint32_t duration,
                  uint32_t size,
                  uint32_t default_flags,
                  off64_t& offset,
                  uint64_t& decode_time,
                  FragmentTrack& track) {
  std::vector<uint8_t> bytes;
  if (trun.data_size() < 8 || !ReadPayload(source, trun, bytes)) {
    return ERROR_MALFORMED;
  }
  BoxWords reader(bytes);
  uint32_t flags = 0;
  uint32_t count = 0;
  if (!reader.ReadUInt32(&flags) || !reader.ReadUInt32(&count) ||
      (flags >> 24) > 1) {
    return ERROR_MALFORMED;
  }
  if (flags & 0x001) {
    uint32_t raw = 0;
    if (!reader.ReadUInt32(&raw)) {
      return ERROR_MALFORMED;
    }
    const auto delta = std::bit_cast<int32_t>(raw);
    if (delta > 0 && delta > file_size - base) {
      return ERROR_MALFORMED;
    }
    offset = base + delta;
  }
  uint32_t first_flags = default_flags;
  if ((flags & 0x004) && !reader.ReadUInt32(&first_flags)) {
    return ERROR_MALFORMED;
  }

  for (uint32_t i = 0; i < count; ++i) {
    uint32_t sample_duration = duration;
    uint32_t sample_size = size;
    uint32_t sample_flags = i == 0 ? first_flags : default_flags;
    uint32_t composition = 0;
    if (((flags & 0x100) && !reader.ReadUInt32(&sample_duration)) ||
        ((flags & 0x200) && !reader.ReadUInt32(&sample_size)) ||
        ((flags & 0x400) && !reader.ReadUInt32(&sample_flags)) ||
        ((flags & 0x800) && !reader.ReadUInt32(&composition)) ||
        sample_size == 0 || offset < 0 || offset > file_size ||
        sample_size > file_size - offset) {
      return ERROR_MALFORMED;
    }
    // Leave room for a positive composition offset and the conversion to us.
    constexpr int64_t kMaxTicks =
        std::numeric_limits<int64_t>::max() / 1'000'000;
    if (decode_time > kMaxTicks - uint64_t{composition} - sample_duration) {
      return ERROR_MALFORMED;
    }
    if (track.timescale != 0) {
      const auto dts = static_cast<int64_t>(decode_time);
      const int64_t cts = (flags >> 24) == 1
                              ? int64_t{std::bit_cast<int32_t>(composition)}
                              : int64_t{composition};
      const auto scale = track.timescale;
      const int64_t dts_us = TicksToUs(dts, scale);
      track.samples.push_back(
          {.offset = offset,
           .size = sample_size,
           .pts_us = TicksToUs(dts + cts, scale),
           .dts_us = dts_us,
           .duration_us = TicksToUs(dts + sample_duration, scale) - dts_us,
           .is_sync = (sample_flags & 0x10000) == 0});
    }
    offset += sample_size;
    decode_time += sample_duration;
  }
  return OK;
}

status_t IndexTrackFragment(
    DataSourceBase* source,
    const BoxHeader& traf,
    off64_t moof_offset,
    off64_t file_size,
    off64_t& implicit_base,
    std::map<uint32_t, FragmentTrack>& tracks,
    std::vector<std::shared_ptr<media::DrmInitData>>& affected) {
  BoxHeader tfhd{}, tfdt{};
  EncryptionBoxes boxes{.fragment = true};
  std::vector<BoxHeader> runs;
  const status_t err =
      VisitChildren(source, traf, [&](const BoxHeader& box) -> status_t {
        if (!boxes.Add(source, box)) {
          return status_t{ERROR_MALFORMED};
        }
        if (box.type == FOURCC_tfhd) {
          tfhd = box;
        }
        if (box.type == FOURCC_tfdt) {
          tfdt = box;
        }
        if (box.type == FOURCC_trun) {
          runs.push_back(box);
        }
        return OK;
      });
  if (err != OK) {
    return err;
  }
  std::vector<uint8_t> bytes;
  if (tfhd.size == 0 || tfhd.data_size() < 8 || tfhd.data_size() > 32 ||
      !ReadPayload(source, tfhd, bytes)) {
    return ERROR_MALFORMED;
  }
  BoxWords reader(bytes);
  uint32_t flags = 0;
  uint32_t id = 0;
  if (!reader.ReadUInt32(&flags) || !reader.ReadUInt32(&id) || id == 0) {
    return ERROR_MALFORMED;
  }
  auto& track = tracks[id];
  if (track.drm) {
    affected.push_back(track.drm);
  }
  const size_t first = track.samples.size();
  uint64_t base = (flags & 0x020000) ? moof_offset : implicit_base;
  uint32_t description = track.description;
  uint32_t duration = track.duration;
  uint32_t size = track.size;
  uint32_t sample_flags = track.flags;
  if (((flags & 0x001) && !reader.ReadUInt64(&base)) ||
      ((flags & 0x002) && !reader.ReadUInt32(&description)) ||
      ((flags & 0x008) && !reader.ReadUInt32(&duration)) ||
      ((flags & 0x010) && !reader.ReadUInt32(&size)) ||
      ((flags & 0x020) && !reader.ReadUInt32(&sample_flags)) ||
      std::cmp_greater(base, file_size)) {
    return ERROR_MALFORMED;
  }
  const bool clear = description == 2 && track.protection.has_clear_alternate;
  if (track.timescale != 0 && description != 1 && !clear) {
    return ERROR_UNSUPPORTED;
  }

  uint64_t decode_time = track.next_decode_time;
  if (tfdt.size != 0) {
    uint32_t version = 0;
    if (tfdt.data_size() < 8 ||
        !source->GetUInt32(tfdt.data_offset(), &version)) {
      return ERROR_MALFORMED;
    }
    if ((version >> 24) == 1) {
      if (tfdt.data_size() < 12 ||
          !source->GetUInt64(tfdt.data_offset() + 4, &decode_time)) {
        return ERROR_MALFORMED;
      }
    } else {
      uint32_t time = 0;
      if ((version >> 24) != 0 ||
          !source->GetUInt32(tfdt.data_offset() + 4, &time)) {
        return ERROR_MALFORMED;
      }
      decode_time = time;
    }
  }

  auto offset = static_cast<off64_t>(base);
  off64_t data_end = 0;
  for (const BoxHeader& run : runs) {
    const auto previous = track.samples.size();
    const status_t run_result =
        IndexRun(source, run, file_size, static_cast<off64_t>(base), duration,
                 size, sample_flags, offset, decode_time, track);
    if (run_result != OK) {
      return run_result;
    }
    if (!boxes.senc.size && boxes.saio.size) {
      boxes.group_samples.push_back(
          static_cast<uint32_t>(track.samples.size() - previous));
    }
    data_end = std::max(data_end, offset);
  }
  if (data_end > 0) {
    implicit_base = data_end;
  }
  std::vector<SampleCrypto> encryption;
  // Some FFmpeg muxers repeat all previous senc records in each traf.
  // Accept a cumulative table only if the entire prefix matches our index.
  const auto& senc = boxes.senc;
  uint32_t records = 0;
  if (senc.data_size() >= 8 &&
      !source->GetUInt32(senc.data_offset() + 4, &records)) {
    return ERROR_IO;
  }
  const size_t begin = records == track.samples.size() ? 0 : first;
  Protection unprotected;
  const auto result = ReadEncryption(source, boxes, static_cast<off64_t>(base),
                                     clear ? unprotected : track.protection,
                                     track.samples.size() - begin, encryption);
  if (result != OK) {
    return result;
  }
  for (size_t i = 0; i < encryption.size(); ++i) {
    auto& crypto = track.samples[begin + i].crypto;
    if (begin + i < first) {
      if (static_cast<bool>(crypto) != static_cast<bool>(encryption[i]) ||
          (crypto && *crypto != *encryption[i])) {
        return ERROR_MALFORMED;
      }
    } else {
      crypto = std::move(encryption[i]);
    }
  }
  track.next_decode_time = decode_time;
  return OK;
}

}  // namespace

status_t ReadFragmentDefaults(DataSourceBase* source,
                              const BoxHeader& mvex,
                              std::map<uint32_t, FragmentTrack>& tracks) {
  return VisitChildren(source, mvex, [&](const BoxHeader& box) -> status_t {
    if (box.type != FOURCC_trex) {
      return OK;
    }
    uint32_t id = 0;
    if (box.data_size() < 24 ||
        !source->GetUInt32(box.data_offset() + 4, &id) || id == 0) {
      return ERROR_MALFORMED;
    }
    auto& track = tracks[id];
    if (!source->GetUInt32(box.data_offset() + 8, &track.description) ||
        !source->GetUInt32(box.data_offset() + 12, &track.duration) ||
        !source->GetUInt32(box.data_offset() + 16, &track.size) ||
        !source->GetUInt32(box.data_offset() + 20, &track.flags)) {
      return ERROR_IO;
    }
    return OK;
  });
}

status_t IndexMovieFragment(DataSourceBase* source,
                            const BoxHeader& moof,
                            off64_t file_size,
                            std::map<uint32_t, FragmentTrack>& tracks) {
  off64_t implicit_base = moof.offset;
  std::vector<BoxHeader> pssh;
  std::vector<std::shared_ptr<media::DrmInitData>> affected;
  const auto result =
      VisitChildren(source, moof, [&](const BoxHeader& box) -> status_t {
        if (box.type == FourCC('p', 's', 's', 'h')) {
          pssh.push_back(box);
        }
        if (box.type != FOURCC_traf) {
          return OK;
        }
        return IndexTrackFragment(source, box, moof.offset, file_size,
                                  implicit_base, tracks, affected);
      });
  if (result != OK) {
    return result;
  }
  for (const auto& drm : affected) {
    for (const auto& box : pssh) {
      const auto err = ReadPssh(source, box, drm->schemes);
      if (err != OK) {
        return err;
      }
    }
  }
  return OK;
}

status_t ValidateFragmentSamples(
    const std::map<uint32_t, FragmentTrack>& tracks,
    std::span<const BoxHeader> media_data) {
  for (const auto& [id, track] : tracks) {
    for (const auto& sample : track.samples) {
      const auto after = std::ranges::upper_bound(media_data, sample.offset, {},
                                                  &BoxHeader::data_offset);
      if (after == media_data.begin()) {
        return ERROR_MALFORMED;
      }
      const auto& mdat = *std::prev(after);
      if (sample.size > mdat.offset + mdat.size - sample.offset) {
        return ERROR_MALFORMED;
      }
    }
  }
  return OK;
}

std::vector<SegmentBoundary> ReadSegmentIndex(DataSourceBase* source,
                                              const BoxHeader& box,
                                              uint32_t track_id,
                                              off64_t file_size,
                                              bool allow_nested) {
  std::vector<uint8_t> bytes;
  // The reference count is a 16-bit field. Each reference occupies 12 bytes.
  if (box.offset < 0 || box.offset > file_size ||
      box.size > file_size - box.offset || box.header_size < 0 ||
      box.size < box.header_size || box.data_size() < 24 ||
      box.data_size() > 32 + 12 * 65535 || !ReadPayload(source, box, bytes)) {
    return {};
  }
  BoxWords reader(bytes);
  uint32_t version = 0, id = 0, scale = 0, count = 0;
  if (!reader.ReadUInt32(&version) || !reader.ReadUInt32(&id) ||
      id != track_id || !reader.ReadUInt32(&scale) || !scale) {
    return {};
  }
  uint64_t time = 0, skip = 0;
  if (version == 0) {
    uint32_t start = 0, first = 0;
    if (!reader.ReadUInt32(&start) || !reader.ReadUInt32(&first)) {
      return {};
    }
    time = start;
    skip = first;
  } else if (version != 0x01000000 || !reader.ReadUInt64(&time) ||
             !reader.ReadUInt64(&skip)) {
    return {};
  }
  off64_t offset = box.offset + box.size;
  if (std::cmp_greater(skip, file_size - offset) ||
      !reader.ReadUInt32(&count) || !count || count > 65535) {
    return {};
  }
  offset += static_cast<off64_t>(skip);
  std::vector<SegmentBoundary> index;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t size = 0, duration = 0, sap = 0;
    if (!reader.ReadUInt32(&size)) {
      return {};
    }
    const bool nested = (size & 0x80000000U) != 0;
    size &= 0x7fffffffU;
    if ((nested && !allow_nested) || size < 8 || size > file_size - offset ||
        !reader.ReadUInt32(&duration) || !duration ||
        !reader.ReadUInt32(&sap) || (!nested && sap != 0x90000000U) ||
        time > uint64_t{INT64_MAX} / 1000000 - duration) {
      return {};
    }
    index.push_back({.offset = offset,
                     .time_us = TicksToUs(static_cast<int64_t>(time), scale),
                     .nested = nested});
    time += duration;
    offset += size;
  }
  index.push_back({.offset = offset,
                   .time_us = TicksToUs(static_cast<int64_t>(time), scale)});
  return index;
}

status_t IndexMediaSegment(DataSourceBase* source,
                           std::map<uint32_t, FragmentTrack>& tracks,
                           off64_t offset,
                           off64_t end) {
  if (!end && source->GetSize(&end) != OK) {
    return ERROR_IO;
  }
  std::vector<BoxHeader> media_data;
  while (offset < end) {
    BoxHeader box{};
    if (end - offset < 8 || ReadBoxHeader(source, offset, &box) != OK ||
        box.size > end - offset) {
      return ERROR_MALFORMED;
    }
    if (box.type == FOURCC_moof) {
      const status_t err = IndexMovieFragment(source, box, end, tracks);
      if (err != OK) {
        return err;
      }
    } else if (box.type == FOURCC_mdat) {
      media_data.push_back(box);
    }
    offset += box.size;
  }
  return ValidateFragmentSamples(tracks, media_data);
}

}  // namespace ave::isobmff
