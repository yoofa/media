#include "vobsub.h"

#include <algorithm>
#include <charconv>
#include <limits>

#include "base/byte_utils.h"

namespace ave::media {
namespace {

std::string_view Trim(std::string_view field) {
  const auto start = field.find_first_not_of(" \t\r");
  return start == field.npos
             ? std::string_view{}
             : field.substr(start, field.find_last_not_of(" \t\r") - start + 1);
}

std::string_view Take(std::string_view& text, char delimiter) {
  const auto end = text.find(delimiter);
  const auto first = text.substr(0, end);
  text.remove_prefix(end == text.npos ? text.size() : end + 1);
  return Trim(first);
}

template <typename T>
std::optional<T> Number(std::string_view field, int base = 10) {
  if (field.empty()) {
    return {};
  }
  T result = 0;
  const auto* end = field.data() + field.size();
  const auto parsed = std::from_chars(field.data(), end, result, base);
  if (parsed.ec != std::errc{} || parsed.ptr != end) {
    return {};
  }
  return result;
}

std::optional<int64_t> Time(std::string_view value) {
  const auto hour = Number<uint32_t>(Take(value, ':'));
  const auto minute = Number<uint32_t>(Take(value, ':'));
  const auto second = Number<uint32_t>(Take(value, ':'));
  const auto ms = Number<uint32_t>(value);
  if (!hour || !minute || !second || !ms || *minute >= 60 || *second >= 60 ||
      *ms >= 1000) {
    return {};
  }
  return (((static_cast<int64_t>(*hour) * 60 + *minute) * 60 + *second) * 1000 +
          *ms) *
         1000;
}

// An IDX file position points to the first pack carrying the SPU. A picture
// can span several private_stream_1 PES packets, with padding between packs.
std::vector<uint8_t> ReadSpu(std::span<const uint8_t> bytes,
                             uint8_t stream_id) {
  std::vector<uint8_t> unit;
  size_t size = 0;
  bytes = bytes.first(std::min<size_t>(bytes.size(), 256 * 1024));
  while (bytes.size() >= 6) {
    if (bytes[0] != 0 || bytes[1] != 0 || bytes[2] != 1) {
      return {};
    }
    const auto code = bytes[3];
    size_t length = 6 + base::U16_AT(bytes.data() + 4);
    if (code == 0xba) {
      if ((bytes[4] & 0xc0) == 0x40 && bytes.size() >= 14) {
        length = 14 + (bytes[13] & 7);
      } else if ((bytes[4] & 0xf0) == 0x20) {
        length = 12;
      } else {
        return {};
      }
    }
    if (length > bytes.size()) {
      return {};
    }
    const auto packet = bytes.first(length);
    bytes = bytes.subspan(length);
    if (code != 0xbd || packet.size() < 10 || (packet[6] & 0xc0) != 0x80) {
      continue;
    }
    const size_t payload = 9 + packet[8];
    if (payload >= packet.size() || packet[payload] != stream_id) {
      continue;
    }
    const auto part = packet.subspan(payload + 1);
    unit.insert(unit.end(), part.begin(), part.end());
    if (size == 0 && unit.size() >= 2) {
      size = base::U16_AT(unit.data());
      if (size < 4) {
        return {};
      }
    }
    if (size != 0 && unit.size() >= size) {
      unit.resize(size);
      return unit;
    }
  }
  return {};
}

}  // namespace

std::shared_ptr<VobSub> VobSub::Open(std::string_view index) {
  if (index.size() > 2 * 1024 * 1024) {
    return {};
  }
  auto source = std::make_shared<VobSub>();
  source->width_ = 720;
  source->height_ = 480;
  for (size_t i = 0; i < source->palette_.size(); ++i) {
    source->palette_[i] = static_cast<uint32_t>(i) * 0x111111;
  }
  while (!index.empty()) {
    auto line = Take(index, '\n');
    if (line.starts_with("size:")) {
      line.remove_prefix(5);
      const auto width = Number<int>(Take(line, 'x'));
      const auto height = Number<int>(Trim(line));
      if (!width || !height || *width <= 0 || *height <= 0 || *width > 4096 ||
          *height > 4096) {
        return {};
      }
      source->width_ = *width;
      source->height_ = *height;
    } else if (line.starts_with("palette:")) {
      line.remove_prefix(8);
      for (auto& entry : source->palette_) {
        const auto color = Number<uint32_t>(Take(line, ','), 16);
        if (!color || *color > 0xffffff) {
          return {};
        }
        entry = *color;
      }
    }
  }
  return source;
}

std::shared_ptr<VobSub> VobSub::OpenPair(std::string_view index,
                                         std::span<const uint8_t> sectors) {
  auto source = Open(index);
  if (!source || !index.starts_with("# VobSub index file")) {
    return {};
  }
  int default_stream = 0;
  int current_stream = -1;
  while (!index.empty()) {
    auto line = Take(index, '\n');
    if (line.starts_with("langidx:")) {
      default_stream = Number<int>(Trim(line.substr(8))).value_or(0);
    } else if (line.starts_with("id:")) {
      const auto marker = line.find("index:");
      current_stream =
          marker == line.npos
              ? -1
              : Number<int>(Trim(line.substr(marker + 6))).value_or(-1);
    } else if (line.starts_with("timestamp:") &&
               current_stream == default_stream && current_stream >= 0 &&
               current_stream < 32) {
      line.remove_prefix(10);
      const auto time = Time(Take(line, ','));
      line = Trim(line);
      if (!time || !line.starts_with("filepos:")) {
        continue;
      }
      const auto offset = Number<size_t>(Trim(line.substr(8)), 16);
      if (offset && *offset < sectors.size()) {
        auto unit = ReadSpu(sectors.subspan(*offset),
                            static_cast<uint8_t>(0x20 + current_stream));
        source->AddPacket(unit, *time, 0);
      }
    }
  }
  return source->pictures_.empty() ? nullptr : source;
}

bool VobSub::AddPacket(std::span<const uint8_t> packet,
                       int64_t pts_us,
                       int64_t duration_us) {
  if (packet.size() < 8 || pts_us < 0 || pts_us > INT64_MAX - 1000000000) {
    return false;
  }
  const size_t size = base::U16_AT(packet.data());
  const size_t control = base::U16_AT(packet.data() + 2);
  if (size > packet.size() || control < 4 || control + 4 >= size ||
      bytes_ + control > 64 * 1024 * 1024 || pictures_.size() >= 100000) {
    return false;
  }
  packet = packet.first(size);
  Picture picture{};
  uint16_t colors = 0x3210, alpha = 0xfff0;
  int64_t start = -1;
  std::optional<int64_t> end;
  bool have_area = false, have_offsets = false;
  for (size_t sequence = control; sequence + 4 < size;) {
    const auto* data = packet.data() + sequence;
    const int64_t time =
        pts_us + static_cast<int64_t>(base::U16_AT(data)) * 102400 / 9;
    const size_t next = base::U16_AT(data + 2);
    if (next != sequence && (next < sequence + 5 || next + 4 >= size)) {
      return false;
    }
    auto commands = packet.subspan(
        sequence + 4, (next == sequence ? size : next) - sequence - 4);
    while (!commands.empty() && commands.front() != 0xff) {
      const auto command = commands.front();
      commands = commands.subspan(1);
      const auto* args = commands.data();
      size_t length = 0;
      switch (command) {
        case 0:
        case 1:
          start = time;
          break;
        case 2:
          end = time;
          break;
        case 3:
        case 4:
          length = 2;
          if (commands.size() < length) {
            return false;
          }
          (command == 3 ? colors : alpha) = base::U16_AT(args);
          break;
        case 5: {
          length = 6;
          if (commands.size() < length) {
            return false;
          }
          picture.x = (args[0] << 4) | (args[1] >> 4);
          const int right = ((args[1] & 15) << 8) | args[2];
          picture.y = (args[3] << 4) | (args[4] >> 4);
          const int bottom = ((args[4] & 15) << 8) | args[5];
          picture.width = right - picture.x + 1;
          picture.height = bottom - picture.y + 1;
          have_area = true;
          break;
        }
        case 6:
          length = 4;
          if (commands.size() < length) {
            return false;
          }
          picture.fields[0] = base::U16_AT(args);
          picture.fields[1] = base::U16_AT(args + 2);
          have_offsets = true;
          break;
        case 7:
          if (commands.size() < 2) {
            return false;
          }
          length = base::U16_AT(args);
          if (length < 2 || length > commands.size()) {
            return false;
          }
          break;
        default:
          return false;
      }
      commands = commands.subspan(length);
    }
    if (commands.empty()) {
      return false;
    }
    if (next == sequence) {
      break;
    }
    sequence = next;
  }
  if (start < 0 || !have_area || !have_offsets || picture.width <= 0 ||
      picture.height <= 0 || picture.width > width_ ||
      picture.height > height_ || picture.x >= width_ || picture.y >= height_ ||
      picture.fields[0] < 4 || picture.fields[0] >= control ||
      picture.fields[1] < 4 || picture.fields[1] >= control) {
    return false;
  }
  picture.end_us = end.value_or(
      pts_us + std::clamp<int64_t>(duration_us > 0 ? duration_us : 5000000, 1,
                                   INT64_MAX - pts_us));
  if (picture.end_us <= start || pictures_.contains(start)) {
    return false;
  }
  for (auto& rgba : picture.colors) {
    const auto color = palette_[colors & 15];
    rgba = {static_cast<uint8_t>(color >> 16), static_cast<uint8_t>(color >> 8),
            static_cast<uint8_t>(color),
            static_cast<uint8_t>((alpha & 15) * 17)};
    colors >>= 4;
    alpha >>= 4;
  }
  const auto rle = packet.first(control);
  picture.rle.assign(rle.begin(), rle.end());
  bytes_ += picture.rle.size();
  pictures_.emplace(start, std::move(picture));
  return true;
}

SubtitleCues VobSub::Decode(const Picture& picture) const {
  SubtitleBitmap bitmap{.width = picture.width,
                        .height = picture.height,
                        .stride = picture.width * 4,
                        .pixels = {}};
  bitmap.pixels.resize(static_cast<size_t>(bitmap.stride) * bitmap.height);
  std::array<size_t, 2> fields = {picture.fields[0] * 2, picture.fields[1] * 2};
  for (int y = 0; y < picture.height; ++y) {
    size_t& cursor = fields[y % 2];
    const auto nibble = [&]() {
      const auto value = picture.rle[cursor / 2];
      return (cursor++ % 2 == 0) ? (value >> 4) : (value & 15);
    };
    for (int x = 0; x < picture.width;) {
      if (cursor >= picture.rle.size() * 2) {
        return {};
      }
      int code = nibble();
      for (int limit = 4; limit <= 64 && code < limit; limit *= 4) {
        if (cursor >= picture.rle.size() * 2) {
          return {};
        }
        code = (code << 4) | nibble();
      }
      const int count = code >> 2;
      const int run = count == 0 ? picture.width - x : count;
      if (run > picture.width - x) {
        return {};
      }
      auto* dest =
          bitmap.pixels.data() + static_cast<size_t>(y) * bitmap.stride + x * 4;
      for (int i = 0; i < run; ++i) {
        std::ranges::copy(picture.colors[code & 3], dest + i * 4);
      }
      x += run;
    }
    cursor += cursor % 2;
  }
  const auto width = static_cast<float>(width_);
  const auto height = static_cast<float>(height_);
  const SubtitleLayout layout{
      .x = static_cast<float>(picture.x) / width,
      .y = static_cast<float>(picture.y) / height,
      .width = static_cast<float>(picture.width) / width,
      .height = static_cast<float>(picture.height) / height,
      .canvas_width = width_,
      .canvas_height = height_};
  return {std::make_shared<SubtitleCue>(
      SubtitleCue{.content = std::move(bitmap), .layout = layout})};
}

SubtitleSnapshot VobSub::At(int64_t time_us) {
  SubtitleSnapshot snapshot;
  const auto next = pictures_.upper_bound(time_us);
  if (next != pictures_.end()) {
    snapshot.next_us = next->first;
  }
  if (next != pictures_.begin()) {
    const auto current = std::prev(next);
    if (time_us < current->second.end_us) {
      if (cached_ != current->first) {
        cached_ = current->first;
        cues_ = Decode(current->second);
      }
      snapshot.cues = cues_;
      snapshot.next_us =
          std::min(snapshot.next_us.value_or(current->second.end_us),
                   current->second.end_us);
    }
  }
  return snapshot;
}

}  // namespace ave::media
