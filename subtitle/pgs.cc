#include "pgs.h"

#include <algorithm>
#include <array>

#include "base/byte_utils.h"

namespace ave::media {
namespace {
constexpr int kPalette = 0x14;
constexpr int kObject = 0x15;
constexpr int kComposition = 0x16;
constexpr int kEnd = 0x80;
constexpr size_t kMaxPixels = 8 * 1024 * 1024;
constexpr size_t kMaxBytes = 64 * 1024 * 1024;
using Bytes = std::span<const uint8_t>;
using Color = std::array<uint8_t, 4>;
using Palette = std::array<Color, 256>;

struct Object {
  int width, height;
  size_t size;
  std::vector<uint8_t> rle;
};

struct Placement {
  int id, x, y;
  int crop_x = 0, crop_y = 0, crop_width = 0, crop_height = 0;
};

bool ReadSegment(Bytes& packet, uint8_t& type, Bytes& payload) {
  if (packet.size() < 3) {
    return false;
  }
  const size_t length = base::U16_AT(packet.data() + 1);
  if (length > packet.size() - 3) {
    return false;
  }
  type = packet[0];
  payload = packet.subspan(3, length);
  packet = packet.subspan(3 + length);
  return true;
}

bool ExpandObject(const Object& object, std::vector<uint8_t>& pixels) {
  if (object.rle.size() != object.size) {
    return false;
  }
  pixels.assign(static_cast<size_t>(object.width) * object.height, 0);
  size_t at = 0;
  int x = 0;
  int y = 0;
  while (at < object.rle.size()) {
    if (y >= object.height) {
      return false;
    }
    uint8_t color = object.rle[at++];
    int run = 1;
    if (color == 0) {
      if (at == object.rle.size()) {
        return false;
      }
      const uint8_t flags = object.rle[at++];
      if (!flags) {
        x = 0;
        ++y;
        continue;
      }
      run = flags & 0x3f;
      if ((flags & 0x40) != 0) {
        if (at == object.rle.size()) {
          return false;
        }
        run = (run << 8) | object.rle[at++];
      }
      if ((flags & 0x80) != 0) {
        if (at == object.rle.size()) {
          return false;
        }
        color = object.rle[at++];
      }
    }
    if (!run || run > object.width - x) {
      return false;
    }
    const size_t offset = static_cast<size_t>(y) * object.width + x;
    std::fill_n(pixels.data() + offset, run, color);
    x += run;
  }
  return y == object.height || (y == object.height - 1 && x == object.width);
}

class Decoder {
 public:
  bool Read(Bytes packet);
  std::optional<SubtitleCues> Render() const;

 private:
  bool SetComposition(Bytes data);
  bool SetPalette(Bytes data);
  bool AddObject(Bytes data);

  std::map<int, Palette> palettes_;
  std::map<int, Object> objects_;
  std::vector<Placement> placements_;
  int width_ = 0, height_ = 0, palette_ = 0;
  size_t object_bytes_ = 0;
};

bool Decoder::SetComposition(Bytes data) {
  if (data.size() < 11) {
    return false;
  }
  width_ = base::U16_AT(data.data());
  height_ = base::U16_AT(data.data() + 2);
  if (width_ <= 0 || height_ <= 0 || width_ > 8192 || height_ > 4320) {
    return false;
  }
  if ((data[7] & 0x80) != 0) {
    palettes_.clear();
    objects_.clear();
    object_bytes_ = 0;
  }
  palette_ = data[9];
  const int count = data[10];
  data = data.subspan(11);
  placements_.clear();
  for (int i = 0; i < count; ++i) {
    if (data.size() < 8) {
      return false;
    }
    Placement placement{.id = base::U16_AT(data.data()),
                        .x = base::U16_AT(data.data() + 4),
                        .y = base::U16_AT(data.data() + 6)};
    const bool cropped = (data[3] & 0x80) != 0;
    data = data.subspan(8);
    if (cropped) {
      if (data.size() < 8) {
        return false;
      }
      placement.crop_x = base::U16_AT(data.data());
      placement.crop_y = base::U16_AT(data.data() + 2);
      placement.crop_width = base::U16_AT(data.data() + 4);
      placement.crop_height = base::U16_AT(data.data() + 6);
      if (!placement.crop_width || !placement.crop_height) {
        return false;
      }
      data = data.subspan(8);
    }
    placements_.push_back(placement);
  }
  return data.empty();
}

bool Decoder::SetPalette(Bytes data) {
  if (data.size() < 2 || (data.size() - 2) % 5 != 0) {
    return false;
  }
  auto& palette = palettes_[data[0]];
  for (size_t i = 2; i < data.size(); i += 5) {
    const int y = (static_cast<int>(data[i + 1]) - 16) * 298;
    const int cr = data[i + 2] - 128;
    const int cb = data[i + 3] - 128;
    const auto channel = [](int value) {
      return static_cast<uint8_t>(std::clamp((value + 128) / 256, 0, 255));
    };
    palette[data[i]] = {channel(y + 459 * cr), channel(y - 55 * cb - 136 * cr),
                        channel(y + 541 * cb), data[i + 4]};
  }
  return true;
}

bool Decoder::AddObject(Bytes data) {
  if (data.size() < 4) {
    return false;
  }
  const int id = base::U16_AT(data.data());
  const uint8_t flags = data[3];
  data = data.subspan(4);
  if ((flags & 0x80) != 0) {
    if (data.size() < 7) {
      return false;
    }
    const size_t length =
        (size_t{data[0]} << 16) | base::U16_AT(data.data() + 1);
    const int width = base::U16_AT(data.data() + 3);
    const int height = base::U16_AT(data.data() + 5);
    if (length <= 4 || length > kMaxPixels || !width || !height ||
        static_cast<size_t>(width) * height > kMaxPixels) {
      return false;
    }
    if (auto old = objects_.find(id); old != objects_.end()) {
      object_bytes_ -= old->second.size;
      objects_.erase(old);
    }
    if (object_bytes_ + length - 4 > 32 * 1024 * 1024) {
      return false;
    }
    object_bytes_ += length - 4;
    objects_.emplace(
        id,
        Object{
            .width = width, .height = height, .size = length - 4, .rle = {}});
    data = data.subspan(7);
  }
  const auto it = objects_.find(id);
  if (it == objects_.end() ||
      data.size() > it->second.size - it->second.rle.size()) {
    return false;
  }
  auto& object = it->second;
  object.rle.insert(object.rle.end(), data.begin(), data.end());
  return (flags & 0x40) == 0 || object.rle.size() == object.size;
}

bool Decoder::Read(Bytes packet) {
  uint8_t type = 0;
  Bytes data;
  while (!packet.empty()) {
    if (!ReadSegment(packet, type, data)) {
      return false;
    }
    if ((type == kComposition && !SetComposition(data)) ||
        (type == kPalette && !SetPalette(data)) ||
        (type == kObject && !AddObject(data))) {
      return false;
    }
  }
  return true;
}

std::optional<SubtitleCues> Decoder::Render() const {
  SubtitleCues cues;
  const auto palette = palettes_.find(palette_);
  size_t displayed_pixels = 0;
  std::vector<uint8_t> pixels;
  for (const auto& placement : placements_) {
    const auto it = objects_.find(placement.id);
    if (palette == palettes_.end() || it == objects_.end()) {
      return {};
    }
    const auto& object = it->second;
    const int width =
        placement.crop_width ? placement.crop_width : object.width;
    const int height =
        placement.crop_height ? placement.crop_height : object.height;
    displayed_pixels += static_cast<size_t>(width) * height;
    if (placement.crop_x + width > object.width ||
        placement.crop_y + height > object.height ||
        displayed_pixels > kMaxPixels || !ExpandObject(object, pixels)) {
      return {};
    }
    SubtitleBitmap bitmap{
        .width = width, .height = height, .stride = width * 4, .pixels = {}};
    bitmap.pixels.reserve(static_cast<size_t>(bitmap.stride) * height);
    for (int y = 0; y < height; ++y) {
      size_t offset = static_cast<size_t>(placement.crop_y + y) * object.width +
                      placement.crop_x;
      for (int x = 0; x < width; ++x) {
        const auto& rgba = palette->second[pixels[offset++]];
        bitmap.pixels.insert(bitmap.pixels.end(), rgba.begin(), rgba.end());
      }
    }
    cues.push_back(std::make_shared<SubtitleCue>(SubtitleCue{
        .content = std::move(bitmap),
        .layout = SubtitleLayout{
            .x = static_cast<float>(placement.x) / static_cast<float>(width_),
            .y = static_cast<float>(placement.y) / static_cast<float>(height_),
            .width = static_cast<float>(width) / static_cast<float>(width_),
            .height = static_cast<float>(height) / static_cast<float>(height_),
            .canvas_width = width_,
            .canvas_height = height_}}));
  }
  return cues;
}
}  // namespace

std::shared_ptr<PgsSource> PgsSource::Open(std::string bytes) {
  if (bytes.size() > kMaxBytes) {
    return {};
  }
  auto source = std::make_shared<PgsSource>();
  Bytes data(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
  std::vector<uint8_t> packet;
  int64_t pts = -1;
  while (!data.empty()) {
    if (data.size() < 13 || data[0] != 'P' || data[1] != 'G') {
      return {};
    }
    const size_t length = 3 + base::U16_AT(data.data() + 11);
    if (length > data.size() - 10) {
      return {};
    }
    if (data[10] == kComposition) {
      pts = static_cast<int64_t>(base::U32_AT(data.data() + 2)) * 100 / 9;
    }
    packet.insert(packet.end(), data.begin() + 10,
                  data.subspan(10 + length).begin());
    if (data[10] == kEnd) {
      if (!source->AddPacket(pts, packet)) {
        return {};
      }
      packet.clear();
      pts = -1;
    }
    data = data.subspan(10 + length);
  }
  return packet.empty() && !source->displays_.empty() ? source : nullptr;
}

bool PgsSource::AddPacket(int64_t pts_us, Bytes packet) {
  if (pts_us < 0 || packet.size() > kMaxBytes) {
    return false;
  }
  bool composition = false;
  bool epoch = false;
  auto remaining = packet;
  uint8_t type = 0;
  Bytes payload;
  while (!remaining.empty()) {
    if (!ReadSegment(remaining, type, payload)) {
      return false;
    }
    if (type == kComposition) {
      if (composition || payload.size() < 11) {
        return false;
      }
      composition = true;
      epoch = (payload[7] & 0x80) != 0;
    } else if (type == kEnd && (!payload.empty() || !remaining.empty())) {
      return false;
    }
  }
  std::scoped_lock lock(mutex_);
  if (composition) {
    pending_.clear();
    pending_pts_ = pts_us;
    pending_epoch_ = epoch;
  }
  if (pending_pts_ < 0 ||
      packet.size() > kMaxBytes - bytes_ - pending_.size()) {
    pending_.clear();
    pending_pts_ = -1;
    return false;
  }
  pending_.insert(pending_.end(), packet.begin(), packet.end());
  if (type != kEnd) {
    return false;
  }
  const auto display_pts = pending_pts_;
  pending_pts_ = -1;
  if (displays_.contains(display_pts) || displays_.size() >= 100000) {
    pending_.clear();
    return false;
  }
  bytes_ += pending_.size();
  displays_.emplace(
      display_pts,
      Display{.epoch = pending_epoch_,
              .packet = std::make_shared<const std::vector<uint8_t>>(
                  std::move(pending_))});
  pending_.clear();
  return true;
}

int64_t PgsSource::DisplayAt(int64_t time) const {
  std::scoped_lock lock(mutex_);
  auto it = displays_.upper_bound(time);
  return it == displays_.begin() ? -1 : std::prev(it)->first;
}

std::optional<int64_t> PgsSource::Next(int64_t display) const {
  std::scoped_lock lock(mutex_);
  auto it = displays_.upper_bound(display);
  return it == displays_.end() ? std::nullopt : std::optional(it->first);
}

std::optional<SubtitleCues> PgsSource::Decode(int64_t display) const {
  std::vector<std::shared_ptr<const std::vector<uint8_t>>> packets;
  {
    std::scoped_lock lock(mutex_);
    const auto end = displays_.find(display);
    if (end == displays_.end()) {
      return {};
    }
    auto start = end;
    while (start != displays_.begin() && !start->second.epoch) {
      --start;
    }
    for (auto it = start; it != std::next(end); ++it) {
      packets.push_back(it->second.packet);
    }
  }
  Decoder decoder;
  for (const auto& packet : packets) {
    if (!decoder.Read(*packet)) {
      return {};
    }
  }
  return decoder.Render();
}
}  // namespace ave::media
