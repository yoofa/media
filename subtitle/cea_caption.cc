#include "cea_caption.h"

#include <algorithm>
#include <array>
#include <bit>
#include <utility>

#include "media/foundation/h264/h264_common.h"

namespace ave::media {
namespace {

size_t ReadSeiValue(std::span<const uint8_t>& bytes) {
  size_t value = 0;
  while (!bytes.empty()) {
    const auto byte = bytes.front();
    bytes = bytes.subspan(1);
    value += byte;
    if (byte != 255) {
      return value;
    }
  }
  return 0;
}

void ReadTriplets(std::span<const uint8_t> payload, std::vector<uint8_t>& out) {
  constexpr std::array<uint8_t, 8> kSignature{0xb5, 0,   0x31, 'G',
                                              'A',  '9', '4',  3};
  if (payload.size() < kSignature.size() + 2 ||
      !std::ranges::equal(payload.first(kSignature.size()), kSignature)) {
    return;
  }
  payload = payload.subspan(kSignature.size());
  const size_t size = (payload.front() & 31) * 3U;
  if (!(payload.front() & 64) || size > payload.size() - 2) {
    return;
  }
  for (size_t i = 2; i < size + 2; i += 3) {
    if ((payload[i] & 0xfc) == 0xfc) {
      out.insert(out.end(), payload.begin() + static_cast<ptrdiff_t>(i),
                 payload.begin() + static_cast<ptrdiff_t>(i + 3));
    }
  }
}

struct Screen {
  static constexpr size_t kRows = 16;
  static constexpr size_t kColumns = 64;
  std::array<std::u32string, kRows> lines;
  size_t row = 0;
  size_t column = 0;

  void Put(char32_t character) {
    if (column < kColumns) {
      auto& line = lines[row];
      line.resize(std::max(line.size(), column + 1), U' ');
      line[column++] = character;
    }
  }

  void Backspace() {
    if (column > 0) {
      --column;
      DeleteToEnd();
    }
  }

  void DeleteToEnd() { lines[row].resize(std::min(column, lines[row].size())); }

  void Scroll(size_t rows, size_t bottom) {
    const size_t top = bottom + 1 - std::min(rows, bottom + 1);
    for (size_t i = top; i < bottom; ++i) {
      lines[i] = std::move(lines[i + 1]);
    }
    lines[bottom].clear();
    column = 0;
  }

  void AppendCue(SubtitleCues& cues,
                 SubtitleLayout layout,
                 bool position_rows) const {
    size_t first = kRows;
    size_t previous = 0;
    std::string text;
    for (size_t i = 0; i < lines.size(); ++i) {
      const auto end = lines[i].find_last_not_of(U' ');
      if (end == std::u32string::npos) {
        continue;
      }
      if (first == kRows) {
        first = i;
      } else {
        text.append(i - previous, '\n');
      }
      previous = i;
      for (const auto c : std::u32string_view(lines[i]).substr(0, end + 1)) {
        if (c < 0x80) {
          text += static_cast<char>(c);
        } else if (c < 0x800) {
          text += static_cast<char>(0xc0 | (c >> 6));
          text += static_cast<char>(0x80 | (c & 63));
        } else {
          text += static_cast<char>(0xe0 | (c >> 12));
          text += static_cast<char>(0x80 | ((c >> 6) & 63));
          text += static_cast<char>(0x80 | (c & 63));
        }
      }
    }
    if (!text.empty()) {
      if (position_rows) {
        layout.y = 0.05F + 0.06F * static_cast<float>(first);
      }
      cues.push_back(std::make_shared<SubtitleCue>(
          SubtitleCue{.content = std::move(text), .layout = layout}));
    }
  }
};

bool SameCues(const SubtitleCues& lhs, const SubtitleCues& rhs) {
  return std::ranges::equal(lhs, rhs, [](const auto& a, const auto& b) {
    return std::get<std::string>(a->content) ==
               std::get<std::string>(b->content) &&
           a->layout == b->layout;
  });
}

}  // namespace

std::vector<uint8_t> ExtractH264Captions(std::span<const uint8_t> access_unit) {
  std::vector<uint8_t> out;
  for (const auto& nal : H264::FindNaluIndices(access_unit)) {
    if (nal.payload_size <= 1 ||
        H264::ParseNaluType(access_unit[nal.payload_start_offset]) !=
            H264::kSei) {
      continue;
    }
    const auto rbsp = H264::ParseRbsp(access_unit.subspan(
        nal.payload_start_offset + 1, nal.payload_size - 1));
    std::span<const uint8_t> bytes(rbsp);
    while (bytes.size() > 1) {
      const auto type = ReadSeiValue(bytes);
      const auto size = ReadSeiValue(bytes);
      if (size > bytes.size()) {
        break;
      }
      if (type == 4) {
        ReadTriplets(bytes.first(size), out);
      }
      bytes = bytes.subspan(size);
    }
  }
  return out;
}

class CeaCaption::Decoder {
 public:
  bool Record(int64_t pts, bool digital, SubtitleTimeline& timeline) {
    SubtitleCues cues;
    if (!digital) {
      displayed_.AppendCue(
          cues, {.x = 0.05F, .y = 0.8F, .width = 0.9F, .height = 0.0F}, true);
    } else {
      for (const auto& window : windows_) {
        if (window.defined && window.visible) {
          window.screen.AppendCue(cues, window.layout, false);
        }
      }
    }
    if (SameCues(last_, cues)) {
      return false;
    }
    last_ = cues;
    timeline.Replace(pts, std::move(cues));
    return true;
  }

  bool Decode608(int service, int field, uint8_t first, uint8_t second) {
    if (field != (service - 1) / 2 || std::popcount(first) % 2 == 0 ||
        std::popcount(second) % 2 == 0) {
      return false;
    }
    first &= 127;
    second &= 127;
    if (first == 0 && second == 0) {
      return false;
    }
    if (first >= 0x10 && first <= 0x1f) {
      channel_ = (first & 8) != 0 ? 2 : 1;
    }
    if (channel_ != (service - 1) % 2 + 1) {
      return false;
    }
    if (first >= 0x10 && first <= 0x1f && second >= 0x20) {
      const auto command = std::pair{first, second};
      if (command == last_control_) {
        last_control_ = {};
        return false;
      }
      last_control_ = command;
      first &= 0x17;
      if ((first == 0x14 || first == 0x15) && second < 0x30) {
        Control608(second);
      } else if (second >= 0x40) {
        static constexpr std::array<size_t, 8> kRows{10, 0, 2, 11, 13, 4, 6, 8};
        auto& screen = Current608();
        screen.row = kRows[first & 7] + ((second & 0x20) != 0 ? 1U : 0U);
        screen.column = (second & 0x10) != 0 ? ((second & 0x0e) / 2U) * 4U : 0;
      } else if (first == 0x17 && second >= 0x21 && second <= 0x23) {
        auto& screen = Current608();
        screen.column =
            std::min(Screen::kColumns, screen.column + second - 0x20U);
      } else if (first == 0x11 && second < 0x30) {
        Current608().Put(U' ');
      } else if (first == 0x11 && second < 0x40) {
        constexpr std::u32string_view kSpecial = U"®°½¿™¢£♪à èâêîôû";
        Current608().Put(kSpecial[second - 0x30]);
      }
      return true;
    }
    last_control_ = {};
    auto& screen = Current608();
    for (const auto c : {first, second}) {
      if (c >= 0x20) {
        switch (c) {
          case 0x2a:
            screen.Put(U'á');
            break;
          case 0x5c:
            screen.Put(U'é');
            break;
          case 0x5e:
            screen.Put(U'í');
            break;
          case 0x5f:
            screen.Put(U'ó');
            break;
          case 0x60:
            screen.Put(U'ú');
            break;
          case 0x7b:
            screen.Put(U'ç');
            break;
          case 0x7c:
            screen.Put(U'÷');
            break;
          case 0x7d:
            screen.Put(U'Ñ');
            break;
          case 0x7e:
            screen.Put(U'ñ');
            break;
          case 0x7f:
            screen.Put(U'█');
            break;
          default:
            screen.Put(c);
            break;
        }
      }
    }
    return first >= 0x20 || second >= 0x20;
  }

  bool Decode708(int service, int type, uint8_t first, uint8_t second) {
    if (type == 3) {
      const size_t words = first & 63;
      expected_ = (words == 0 ? 64 : words) * 2 - 1;
      packet_.assign(1, second);
    } else if (type == 2 && !packet_.empty() &&
               packet_.size() + 2 <= expected_) {
      packet_.push_back(first);
      packet_.push_back(second);
    } else {
      return false;
    }
    if (packet_.size() != expected_) {
      return false;
    }
    bool changed = false;
    std::span<const uint8_t> bytes(packet_);
    while (!bytes.empty() && bytes.front() != 0) {
      int id = bytes.front() >> 5;
      const size_t size = bytes.front() & 31;
      bytes = bytes.subspan(1);
      if (id == 7 && !bytes.empty()) {
        id = bytes.front() & 63;
        bytes = bytes.subspan(1);
      }
      if (size > bytes.size()) {
        break;
      }
      if (id == service) {
        DecodeService(bytes.first(size));
        changed = true;
      }
      bytes = bytes.subspan(size);
    }
    packet_.clear();
    return changed;
  }

 private:
  struct Window {
    Screen screen;
    bool defined = false;
    bool visible = false;
    size_t rows = Screen::kRows;
    SubtitleLayout layout{};
  };

  Screen& Current608() { return pop_on_ ? hidden_ : displayed_; }

  void Control608(uint8_t command) {
    switch (command) {
      case 0x20:
        pop_on_ = true;
        roll_up_ = 0;
        break;
      case 0x21:
        Current608().Backspace();
        break;
      case 0x24:
        Current608().DeleteToEnd();
        break;
      case 0x25:
      case 0x26:
      case 0x27:
        if (roll_up_ == 0) {
          displayed_ = {.row = 14};
          hidden_ = {};
        }
        pop_on_ = false;
        roll_up_ = command - 0x23U;
        break;
      case 0x29:
        pop_on_ = false;
        roll_up_ = 0;
        break;
      case 0x2c:
        displayed_ = {};
        break;
      case 0x2d:
        if (roll_up_ > 0) {
          displayed_.Scroll(roll_up_, displayed_.row);
        }
        break;
      case 0x2e:
        hidden_ = {};
        break;
      case 0x2f:
        std::swap(hidden_, displayed_);
        pop_on_ = true;
        roll_up_ = 0;
        break;
      default:
        break;
    }
  }

  static size_t CommandSize(uint8_t code) {
    if ((code >= 0x88 && code <= 0x8d)) {
      return 1;
    }
    switch (code) {
      case 0x90:
      case 0x92:
        return 2;
      case 0x91:
        return 3;
      case 0x97:
        return 4;
      default:
        if (code >= 0x98 && code <= 0x9f) {
          return 6;
        }
        if (code >= 0x18 && code <= 0x1f) {
          return 2;
        }
        return code >= 0x11 && code <= 0x17 ? 1 : 0;
    }
  }

  void DecodeService(std::span<const uint8_t> bytes) {
    while (!bytes.empty()) {
      const uint8_t code = bytes.front();
      bytes = bytes.subspan(1);
      if (code == 0x10) {
        if (bytes.empty()) {
          return;
        }
        const auto ext = bytes.front();
        bytes = bytes.subspan(1);
        size_t skip = 0;
        if (ext < 0x20) {
          skip = ext / 8;
        } else if (ext >= 0x80 && ext <= 0x8f) {
          skip = ext < 0x88 ? 4 : 5;
        } else if (ext >= 0x90 && ext <= 0x9f && !bytes.empty()) {
          skip = 1U + (bytes.front() & 63);
        } else if (ext == 0x20 || ext == 0x21) {
          windows_[current_].screen.Put(U' ');
        }
        if (skip > bytes.size()) {
          return;
        }
        bytes = bytes.subspan(skip);
        continue;
      }
      const auto size = CommandSize(code);
      if (size > bytes.size()) {
        return;
      }
      Execute(code, bytes.first(size));
      bytes = bytes.subspan(size);
    }
  }

  void Execute(uint8_t code, std::span<const uint8_t> args) {
    if ((code >= 0x20 && code <= 0x7f) || code >= 0xa0) {
      windows_[current_].screen.Put(code == 0x7f ? U'♪' : code);
    } else if (code >= 0x80 && code <= 0x87) {
      current_ = code - 0x80U;
    } else if (code >= 0x88 && code <= 0x8c) {
      for (size_t i = 0; i < windows_.size(); ++i) {
        if ((args[0] & (1U << i)) == 0) {
          continue;
        }
        auto& window = windows_[i];
        switch (code) {
          case 0x88:
            window.screen = {};
            break;
          case 0x89:
            window.visible = true;
            break;
          case 0x8a:
            window.visible = false;
            break;
          case 0x8b:
            window.visible = !window.visible;
            break;
          case 0x8c:
            window = {};
            break;
          default:
            break;
        }
      }
    } else if (code >= 0x98 && code <= 0x9f) {
      current_ = code - 0x98U;
      auto& window = windows_[current_];
      const bool relative = (args[1] & 0x80) != 0;
      const int anchor = std::min(8, args[3] >> 4);
      using Anchor = SubtitleLayout::Anchor;
      window.defined = true;
      window.visible = (args[0] & 0x20) != 0;
      window.rows = 1U + (args[3] & 15);
      window.layout = {
          .x = std::clamp(
              static_cast<float>(args[2]) / (relative ? 99.F : 209.F), 0.05F,
              0.95F),
          .y = std::clamp(
              static_cast<float>(args[1] & 127) / (relative ? 99.F : 74.F),
              0.05F, 0.95F),
          .width =
              std::min(0.9F, static_cast<float>(1 + (args[4] & 63)) / 42.F),
          .height = 0.0F,
          .horizontal = static_cast<Anchor>(anchor % 3),
          .vertical = static_cast<Anchor>(anchor / 3),
      };
      window.screen.row = std::min(window.screen.row, window.rows - 1);
    } else if (code == 0x8f) {
      windows_ = {};
      current_ = 0;
    } else {
      auto& window = windows_[current_];
      auto& screen = window.screen;
      switch (code) {
        case 0x08:
          screen.Backspace();
          break;
        case 0x0c:
          screen = {};
          break;
        case 0x0d:
          if (screen.row + 1 < window.rows) {
            ++screen.row;
            screen.column = 0;
          } else {
            screen.Scroll(window.rows, screen.row);
          }
          break;
        case 0x0e:
          screen.column = 0;
          screen.DeleteToEnd();
          break;
        case 0x92:
          screen.row = std::min<size_t>(args[0] & 15, window.rows - 1);
          screen.column = args[1] & 63;
          break;
        default:
          break;
      }
    }
  }

  Screen hidden_, displayed_;
  size_t roll_up_ = 0;
  bool pop_on_ = true;
  int channel_ = 1;
  std::pair<uint8_t, uint8_t> last_control_;
  std::array<Window, 8> windows_;
  size_t current_ = 0, expected_ = 0;
  std::vector<uint8_t> packet_;
  SubtitleCues last_;
};

CeaCaption::CeaCaption(bool digital, int service)
    : digital_(digital),
      service_(service),
      decoder_(std::make_unique<Decoder>()) {}
CeaCaption::~CeaCaption() = default;

bool CeaCaption::AddPacket(int64_t pts, std::span<const uint8_t> triplets) {
  if (triplets.empty()) {
    decoder_ = std::make_unique<Decoder>();
    timeline_.Replace(pts, {});
    return true;
  }
  bool changed = false;
  while (triplets.size() >= 3) {
    const int type = triplets[0] & 3;
    if ((triplets[0] & 4) != 0) {
      changed |=
          digital_
              ? decoder_->Decode708(service_, type, triplets[1], triplets[2])
              : decoder_->Decode608(service_, type, triplets[1], triplets[2]);
    }
    triplets = triplets.subspan(3);
  }
  return changed && decoder_->Record(pts, digital_, timeline_);
}

void CeaCaption::Reset() {
  decoder_ = std::make_unique<Decoder>();
  timeline_ = SubtitleTimeline();
}

SubtitleSnapshot CeaCaption::At(int64_t pts) const {
  return timeline_.At(pts);
}

}  // namespace ave::media
