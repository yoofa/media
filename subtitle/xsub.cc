#include "xsub.h"

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>

#include "base/byte_utils.h"
#include "media/foundation/bit_reader.h"

namespace ave::media {
namespace {

std::optional<int64_t> XsubTime(std::string_view time) {
  if (time.size() != 12 || time[2] != ':' || time[5] != ':' || time[8] != '.') {
    return {};
  }
  int64_t value = 0;
  for (const auto length : {2, 2, 2, 3}) {
    int field = 0;
    for (const auto c : time.substr(0, length)) {
      if (c < '0' || c > '9') {
        return {};
      }
      field = field * 10 + c - '0';
    }
    value = value * (length == 3 ? 1000 : 60) + field;
    if (length == 2) {
      time.remove_prefix(3);
    }
  }
  return value * 1000;
}

bool DecodeField(BitReader& bits,
                 int width,
                 int height,
                 int parity,
                 const std::array<std::array<uint8_t, 4>, 4>& palette,
                 std::vector<uint8_t>& pixels) {
  for (int row = parity; row < height; row += 2) {
    for (int column = 0; column < width;) {
      if (bits.numBitsLeft() < 4) {
        return false;
      }
      auto code = bits.getBits(4);
      for (uint32_t minimum : {4U, 16U, 64U}) {
        if (code >= minimum) {
          break;
        }
        if (bits.numBitsLeft() < 4) {
          return false;
        }
        code = (code << 4) | bits.getBits(4);
      }
      const int remaining = width - column;
      const int run = code < 4
                          ? remaining
                          : std::min(static_cast<int>(code >> 2), remaining);
      for (int x = 0; x < run; ++x) {
        const auto offset = static_cast<size_t>(row * width + column + x) * 4;
        std::ranges::copy(palette[code & 3], pixels.data() + offset);
      }
      column += run;
    }
    const auto padding = bits.numBitsLeft() % 8;
    bits.skipBits(padding);
  }
  return true;
}

}  // namespace

std::optional<std::pair<int64_t, int64_t>> XsubTimes(
    std::span<const uint8_t> header) {
  if (header.size() < 27 || header[0] != '[' || header[13] != '-' ||
      header[26] != ']') {
    return {};
  }
  const auto* text = reinterpret_cast<const char*>(header.data());
  const auto start = XsubTime({text + 1, 12});
  const auto end = XsubTime({text + 14, 12});
  if (!start || !end || *end <= *start) {
    return {};
  }
  return std::pair{*start, *end};
}

bool AddXsub(SubtitleTimeline& timeline,
             std::span<const uint8_t> packet,
             bool alpha,
             int canvas_width,
             int canvas_height) {
  const size_t header_size = alpha ? 57 : 53;
  const auto times = XsubTimes(packet);
  if (!times || packet.size() <= header_size || canvas_width <= 0 ||
      canvas_height <= 0) {
    return false;
  }
  const auto* geometry = packet.data() + 27;
  const int width = base::U16LE_AT(geometry);
  const int height = base::U16LE_AT(geometry + 2);
  const int x = base::U16LE_AT(geometry + 4);
  const int y = base::U16LE_AT(geometry + 6);
  if (width <= 0 || height <= 0 || width > 4096 || height > 2160 ||
      x >= canvas_width || y >= canvas_height) {
    return false;
  }
  std::array<std::array<uint8_t, 4>, 4> palette{};
  for (size_t i = 0; i < palette.size(); ++i) {
    std::ranges::copy(packet.subspan(41 + 3 * i, 3), palette[i].begin());
    palette[i][3] = alpha ? packet[53 + i] : i == 0 ? 0 : 255;
  }
  SubtitleBitmap bitmap{
      .width = width,
      .height = height,
      .stride = width * 4,
      .pixels = std::vector<uint8_t>(static_cast<size_t>(width * height) * 4)};
  const auto rle = packet.subspan(header_size);
  BitReader bits(rle.data(), rle.size());
  for (const int parity : {0, 1}) {
    if (!DecodeField(bits, width, height, parity, palette, bitmap.pixels)) {
      return false;
    }
  }
  return timeline.AddBitmap(
      times->first, times->second, std::move(bitmap),
      {.x = static_cast<float>(x) / static_cast<float>(canvas_width),
       .y = static_cast<float>(y) / static_cast<float>(canvas_height),
       .width = static_cast<float>(width) / static_cast<float>(canvas_width),
       .height = static_cast<float>(height) / static_cast<float>(canvas_height),
       .canvas_width = canvas_width,
       .canvas_height = canvas_height});
}

}  // namespace ave::media
