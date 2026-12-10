#include "dvb_subtitle.h"

#include <algorithm>
#include <array>
#include <bit>
#include <utility>

#include "base/byte_utils.h"
#include "media/foundation/bit_reader.h"

namespace ave::media {
namespace {

using Color = std::array<uint8_t, 4>;
using Palette = std::array<Color, 256>;

int ReadBits(BitReader& reader, size_t count) {
  return static_cast<int>(reader.getBitsWithFallback(count, 0));
}

struct Run {
  int count;
  int color;
};

Run Read2BitRun(BitReader& bits) {
  const int color = ReadBits(bits, 2);
  if (color != 0) {
    return {.count = 1, .color = color};
  }
  if (ReadBits(bits, 1)) {
    return {.count = ReadBits(bits, 3) + 3, .color = ReadBits(bits, 2)};
  }
  if (ReadBits(bits, 1)) {
    return {.count = 1, .color = 0};
  }
  switch (ReadBits(bits, 2)) {
    case 1:
      return {.count = 2, .color = 0};
    case 2:
      return {.count = ReadBits(bits, 4) + 12, .color = ReadBits(bits, 2)};
    case 3:
      return {.count = ReadBits(bits, 8) + 29, .color = ReadBits(bits, 2)};
    default:
      return {};
  }
}

Run Read4BitRun(BitReader& bits) {
  const int color = ReadBits(bits, 4);
  if (color != 0) {
    return {.count = 1, .color = color};
  }
  if (!ReadBits(bits, 1)) {
    const int count = ReadBits(bits, 3);
    return {.count = count == 0 ? 0 : count + 2, .color = 0};
  }
  if (!ReadBits(bits, 1)) {
    return {.count = ReadBits(bits, 2) + 4, .color = ReadBits(bits, 4)};
  }
  switch (ReadBits(bits, 2)) {
    case 0:
      return {.count = 1, .color = 0};
    case 1:
      return {.count = 2, .color = 0};
    case 2:
      return {.count = ReadBits(bits, 4) + 9, .color = ReadBits(bits, 4)};
    default:
      return {.count = ReadBits(bits, 8) + 25, .color = ReadBits(bits, 4)};
  }
}

Run Read8BitRun(BitReader& bits) {
  const int color = ReadBits(bits, 8);
  if (color != 0) {
    return {.count = 1, .color = color};
  }
  const int with_color = ReadBits(bits, 1);
  const int count = ReadBits(bits, 7);
  return {.count = count, .color = with_color ? ReadBits(bits, 8) : 0};
}

Color Yuv(int y, int cr, int cb, int transparency) {
  if (y == 0) {
    return {};
  }
  const int luma = std::max(0, y - 16) * 298;
  const auto component = [](int scaled) {
    return static_cast<uint8_t>(std::clamp((scaled + 128) / 256, 0, 255));
  };
  return {component(luma + 409 * (cr - 128)),
          component(luma - 208 * (cr - 128) - 100 * (cb - 128)),
          component(luma + 516 * (cb - 128)),
          static_cast<uint8_t>(255 - transparency)};
}

uint8_t ReverseByte(uint8_t input) {
  uint8_t output = 0;
  for (int i = 0; i < 8; ++i) {
    output = static_cast<uint8_t>((output << 1) | (input & 1));
    input >>= 1;
  }
  return output;
}

std::optional<unsigned> Hamming84(uint8_t value) {
  constexpr std::array<uint8_t, 16> kCodewords{
      0x15, 0x02, 0x49, 0x5e, 0x64, 0x73, 0x38, 0x2f,
      0xd0, 0xc7, 0x8c, 0x9b, 0xa1, 0xb6, 0xfd, 0xea};
  for (size_t i = 0; i < kCodewords.size(); ++i) {
    if (std::popcount(static_cast<unsigned>(value ^ kCodewords[i])) <= 1) {
      return static_cast<unsigned>(i);
    }
  }
  return {};
}
}  // namespace

class DvbSubtitle::Decoder {
 public:
  explicit Decoder(std::span<const uint8_t> descriptor) {
    if (descriptor.size() >= 4) {
      page_ = base::U16_AT(descriptor.data());
      ancillary_ = base::U16_AT(descriptor.data() + 2);
    }
  }

  bool Push(std::span<const uint8_t> data) {
    if (data.size() >= 2 && data.front() == 0x20) {
      data = data.subspan(2);
    }
    bool ready = false;
    while (data.size() >= 6 && data[0] == 0x0f) {
      const auto type = data[1];
      const auto page = base::U16_AT(data.data() + 2);
      const size_t size = base::U16_AT(data.data() + 4);
      data = data.subspan(6);
      if (size > data.size()) {
        break;
      }
      if (!page_ || page == page_ || page == ancillary_) {
        const auto segment = data.first(size);
        switch (type) {
          case 0x10:
            ReadPage(segment);
            break;
          case 0x11:
            ReadRegion(segment);
            break;
          case 0x12:
            ReadClut(segment);
            break;
          case 0x13:
            ReadObject(segment);
            break;
          case 0x14:
            if (size >= 5) {
              width_ = 1 + base::U16_AT(segment.data() + 1);
              height_ = 1 + base::U16_AT(segment.data() + 3);
            }
            break;
          case 0x80:
            ready = true;
            break;
          default:
            break;
        }
      }
      data = data.subspan(size);
    }
    return ready;
  }

  SubtitleCues Render(size_t& bytes) const {
    SubtitleCues cues;
    if (width_ > 4096 || height_ > 2160) {
      return cues;
    }
    for (const auto& [id, point] : page_regions_) {
      const auto region = regions_.find(id);
      if (region == regions_.end() || point.x >= width_ || point.y >= height_) {
        continue;
      }
      const auto& r = region->second;
      const auto size = static_cast<size_t>(r.width * r.height) * 4;
      if (size > 32 * 1024 * 1024 - bytes) {
        break;
      }
      Palette palette{};
      palette[1] = {255, 255, 255, 255};
      palette[2] = {0, 0, 0, 255};
      if (const auto clut = palettes_.find(r.palette);
          clut != palettes_.end()) {
        palette = clut->second;
      }
      SubtitleBitmap bitmap{.width = r.width,
                            .height = r.height,
                            .stride = r.width * 4,
                            .pixels = std::vector<uint8_t>(size)};
      if (r.fill) {
        for (size_t i = 0; i < size; i += 4) {
          std::ranges::copy(palette[r.background], bitmap.pixels.data() + i);
        }
      }
      for (const auto& item : r.objects) {
        if (const auto it = objects_.find(item.id); it != objects_.end()) {
          const auto& object = it->second;
          PaintField(object.top, item.point, r.depth, palette, bitmap,
                     object.transparent);
          PaintField(object.bottom.empty() ? object.top : object.bottom,
                     {.x = item.point.x, .y = item.point.y + 1}, r.depth,
                     palette, bitmap, object.transparent);
        }
      }
      bytes += size;
      cues.push_back(std::make_shared<SubtitleCue>(SubtitleCue{
          .content = std::move(bitmap),
          .layout = SubtitleLayout{
              .x = static_cast<float>(point.x) / static_cast<float>(width_),
              .y = static_cast<float>(point.y) / static_cast<float>(height_),
              .width = static_cast<float>(r.width) / static_cast<float>(width_),
              .height =
                  static_cast<float>(r.height) / static_cast<float>(height_),
              .canvas_width = width_,
              .canvas_height = height_,
          }}));
    }
    return cues;
  }

  int Timeout() const { return timeout_; }

 private:
  struct Point {
    int x, y;
  };
  struct Placement {
    uint16_t id;
    Point point;
  };
  struct Region {
    int width = 0, height = 0, depth = 1;
    uint8_t palette = 0, background = 0;
    bool fill = false;
    std::vector<Placement> objects;
  };
  struct Object {
    std::vector<uint8_t> top, bottom;
    bool transparent = false;
  };

  void ReadPage(std::span<const uint8_t> data) {
    if (data.size() < 2) {
      return;
    }
    timeout_ = data[0];
    const unsigned state = (data[1] >> 2) & 3;
    if (state == 2) {
      regions_.clear();
      palettes_.clear();
      objects_.clear();
      object_bytes_ = 0;
    }
    page_regions_.clear();
    for (size_t i = 2; i + 6 <= data.size() && page_regions_.size() < 32;
         i += 6) {
      page_regions_[data[i]] = {.x = base::U16_AT(data.data() + i + 2),
                                .y = base::U16_AT(data.data() + i + 4)};
    }
  }

  void ReadRegion(std::span<const uint8_t> data) {
    if (data.size() < 10) {
      return;
    }
    const int width = base::U16_AT(data.data() + 2);
    const int height = base::U16_AT(data.data() + 4);
    const int depth = (data[6] >> 2) & 7;
    if (width <= 0 || height <= 0 || width > 4096 || height > 2160 ||
        depth < 1 || depth > 3) {
      return;
    }
    auto background = data[8];
    if (depth == 1) {
      background = (data[9] >> 2) & 3;
    } else if (depth == 2) {
      background = data[9] >> 4;
    }
    Region region{.width = width,
                  .height = height,
                  .depth = depth,
                  .palette = data[7],
                  .background = background,
                  .fill = (data[1] & 8) != 0};
    size_t pos = 10;
    while (pos + 6 <= data.size() && region.objects.size() < 256) {
      const auto* entry = data.data() + pos;
      region.objects.push_back(
          {.id = base::U16_AT(entry),
           .point = {.x = base::U16_AT(entry + 2) & 4095,
                     .y = base::U16_AT(entry + 4) & 4095}});
      const auto type = entry[2] >> 6;
      pos += type == 1 || type == 2 ? 8 : 6;
    }
    regions_[data.front()] = std::move(region);
  }

  void ReadClut(std::span<const uint8_t> data) {
    if (data.size() < 2) {
      return;
    }
    auto& palette = palettes_[data[0]];
    data = data.subspan(2);
    while (data.size() >= 4) {
      const auto index = data[0];
      if ((data[1] & 1) != 0) {
        if (data.size() < 6) {
          return;
        }
        palette[index] = Yuv(data[2], data[3], data[4], data[5]);
        data = data.subspan(6);
      } else {
        const int value = base::U16_AT(data.data() + 2);
        palette[index] = Yuv((value >> 10) * 4, ((value >> 6) & 15) * 16,
                             ((value >> 2) & 15) * 16, (value & 3) * 64);
        data = data.subspan(4);
      }
    }
  }

  void ReadObject(std::span<const uint8_t> data) {
    if (data.size() < 7 || ((data[2] >> 2) & 3) != 0) {
      return;
    }
    const size_t top = base::U16_AT(data.data() + 3);
    const size_t bottom = base::U16_AT(data.data() + 5);
    const uint16_t id = base::U16_AT(data.data());
    if (top + bottom > data.size() - 7) {
      return;
    }
    auto& object = objects_[id];
    object_bytes_ -= object.top.size() + object.bottom.size();
    if (object_bytes_ + top + bottom > 8 * 1024 * 1024) {
      objects_.erase(id);
      return;
    }
    const auto top_field = data.subspan(7, top);
    const auto bottom_field = data.subspan(7 + top, bottom);
    object.top.assign(top_field.begin(), top_field.end());
    object.bottom.assign(bottom_field.begin(), bottom_field.end());
    object.transparent = (data[2] & 2) != 0;
    object_bytes_ += top + bottom;
  }

  static void PaintField(std::span<const uint8_t> data,
                         Point point,
                         int depth,
                         const Palette& palette,
                         SubtitleBitmap& bitmap,
                         bool transparent) {
    std::array<uint8_t, 4> two_to_four{0, 7, 8, 15};
    std::array<uint8_t, 4> two_to_eight{0, 119, 136, 255};
    std::array<uint8_t, 16> four_to_eight{};
    for (size_t i = 0; i < four_to_eight.size(); ++i) {
      four_to_eight[i] = static_cast<uint8_t>(i * 17);
    }
    int x = point.x;
    int y = point.y;
    while (!data.empty() && y < bitmap.height) {
      const auto type = data.front();
      data = data.subspan(1);
      if (type == 0xf0) {
        y += 2;
        x = point.x;
        continue;
      }
      if (type == 0x20 && data.size() >= 2) {
        for (size_t i = 0; i < 4; ++i) {
          two_to_four[i] = (data[i / 2] >> (i % 2 == 0 ? 4 : 0)) & 15;
        }
        data = data.subspan(2);
        continue;
      }
      if (type == 0x21 && data.size() >= 4) {
        std::ranges::copy(data.first(4), two_to_eight.begin());
        data = data.subspan(4);
        continue;
      }
      if (type == 0x22 && data.size() >= 16) {
        std::ranges::copy(data.first(16), four_to_eight.begin());
        data = data.subspan(16);
        continue;
      }
      if (type < 0x10 || type > 0x12) {
        return;
      }
      BitReader bits(data.data(), data.size());
      while (bits.numBitsLeft() > 0) {
        const auto run = type == 0x10   ? Read2BitRun(bits)
                         : type == 0x11 ? Read4BitRun(bits)
                                        : Read8BitRun(bits);
        if (run.count == 0) {
          break;
        }
        auto color = static_cast<size_t>(run.color);
        if (type == 0x10 && depth > 1) {
          color = depth == 2 ? two_to_four[color] : two_to_eight[color];
        } else if (type == 0x11 && depth == 3) {
          color = four_to_eight[color];
        }
        const int limit = std::min(bitmap.width, x + run.count);
        if (!transparent || run.color != 1) {
          for (int column = x; column < limit; ++column) {
            const auto offset =
                static_cast<size_t>(y) * static_cast<size_t>(bitmap.stride) +
                static_cast<size_t>(column) * 4;
            std::ranges::copy(palette[color], bitmap.pixels.data() + offset);
          }
        }
        x = std::max(x, limit);
      }
      const auto consumed = data.size() - bits.numBitsLeft() / 8;
      if (consumed == 0) {
        return;
      }
      data = data.subspan(consumed);
    }
  }

  uint16_t page_ = 0, ancillary_ = 0;
  int width_ = 720, height_ = 576, timeout_ = 0;
  size_t object_bytes_ = 0;
  std::map<uint8_t, Point> page_regions_;
  std::map<uint8_t, Region> regions_;
  std::map<uint8_t, Palette> palettes_;
  std::map<uint16_t, Object> objects_;
};

DvbSubtitle::DvbSubtitle(std::span<const uint8_t> descriptor)
    : decoder_(std::make_unique<Decoder>(descriptor)) {}
DvbSubtitle::~DvbSubtitle() = default;

bool DvbSubtitle::AddPacket(int64_t pts, std::span<const uint8_t> payload) {
  if (!decoder_->Push(payload)) {
    return false;
  }
  size_t bytes = 0;
  auto cues = decoder_->Render(bytes);
  if (const auto found = displays_.find(pts); found != displays_.end()) {
    bytes_ -= found->second.bytes;
    displays_.erase(found);
  }
  const auto timeout = decoder_->Timeout() * int64_t{1'000'000};
  displays_.emplace(
      pts,
      Display{.end = timeout > 0 && pts <= INT64_MAX - timeout ? pts + timeout
                                                               : INT64_MAX,
              .bytes = bytes,
              .cues = std::move(cues)});
  bytes_ += bytes;
  while (bytes_ > 64 * 1024 * 1024 || displays_.size() > 512) {
    bytes_ -= displays_.begin()->second.bytes;
    displays_.erase(displays_.begin());
  }
  return true;
}

SubtitleSnapshot DvbSubtitle::At(int64_t pts) const {
  SubtitleSnapshot output;
  const auto next = displays_.upper_bound(pts);
  if (next != displays_.end()) {
    output.next_us = next->first;
  }
  if (next != displays_.begin()) {
    const auto& display = std::prev(next)->second;
    if (pts < display.end && !display.cues.empty()) {
      output.cues = display.cues;
      output.next_us =
          std::min(display.end, output.next_us.value_or(INT64_MAX));
    }
  }
  return output;
}

TeletextSubtitle::TeletextSubtitle(unsigned page) : page_(page) {}

bool TeletextSubtitle::AddPacket(int64_t pts,
                                 std::span<const uint8_t> payload) {
  if (payload.empty() || payload.front() < 0x10 || payload.front() > 0x1f) {
    return false;
  }
  payload = payload.subspan(1);
  bool page_updated = false;
  while (payload.size() >= 2 && payload[1] <= payload.size() - 2) {
    const auto type = payload[0];
    const auto line = payload.subspan(2, payload[1]);
    payload = payload.subspan(line.size() + 2);
    if ((type != 2 && type != 3) || line.size() != 44 || line[1] != 0xe4) {
      continue;
    }
    const auto lo = Hamming84(ReverseByte(line[2]));
    const auto hi = Hamming84(ReverseByte(line[3]));
    if (!lo || !hi || ((*lo & 7) != (page_ / 100) % 8)) {
      continue;
    }
    const auto row = (*hi << 1) | (*lo >> 3);
    if (row == 0) {
      const auto ones = Hamming84(ReverseByte(line[4]));
      const auto tens = Hamming84(ReverseByte(line[5]));
      receiving_ = ones && tens && (*tens * 10 + *ones == page_ % 100);
      if (receiving_) {
        rows_.clear();
        page_updated = true;
      }
    } else if (receiving_ && row <= 25) {
      page_updated = true;
      std::string text;
      for (const auto value : line.subspan(4)) {
        const auto c = ReverseByte(value);
        text += static_cast<char>(c & 0x7fU);
        if ((c & 0x7fU) < 32 || (c & 0x7fU) == 127) {
          text.back() = ' ';
        }
      }
      const auto start = text.find_first_not_of(' ');
      if (start != text.npos) {
        rows_[row] = text.substr(start, text.find_last_not_of(' ') - start + 1);
      } else {
        rows_.erase(row);
      }
    }
  }
  if (!page_updated) {
    return false;
  }
  std::string text;
  for (const auto& [row, line] : rows_) {
    if (!text.empty()) {
      text += '\n';
    }
    text += line;
  }
  if (text == visible_) {
    return false;
  }
  visible_ = text;
  SubtitleCues cues;
  if (!text.empty()) {
    cues.push_back(std::make_shared<SubtitleCue>(
        SubtitleCue{.content = std::move(text), .layout = std::nullopt}));
  }
  timeline_.Replace(pts, std::move(cues));
  return true;
}

SubtitleSnapshot TeletextSubtitle::At(int64_t pts) const {
  return timeline_.At(pts);
}

}  // namespace ave::media
