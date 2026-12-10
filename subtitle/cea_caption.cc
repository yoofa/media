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
  std::array<std::vector<SubtitleTextSpan>, kRows> pens;
  size_t row = 0;
  size_t column = 0;

  void Put(char32_t character, SubtitleTextSpan style = {}) {
    if (column < kColumns) {
      auto& line = lines[row];
      line.resize(std::max(line.size(), column + 1), U' ');
      auto& pen = pens[row];
      pen.resize(line.size());
      pen[column] = style;
      line[column++] = character;
    }
  }

  void Backspace() {
    if (column > 0) {
      --column;
      if (column < lines[row].size()) {
        lines[row][column] = U' ';
        pens[row][column] = {};
      }
    }
  }

  void DeleteToEnd() {
    lines[row].resize(std::min(column, lines[row].size()));
    pens[row].resize(lines[row].size());
  }

  void Scroll(size_t rows, size_t bottom) {
    const size_t top = bottom + 1 - std::min(rows, bottom + 1);
    for (size_t i = top; i < bottom; ++i) {
      lines[i] = std::move(lines[i + 1]);
      pens[i] = std::move(pens[i + 1]);
    }
    lines[bottom].clear();
    pens[bottom].clear();
    column = 0;
  }

  void AppendCue(SubtitleCues& cues,
                 SubtitleLayout layout,
                 bool position_rows) const {
    size_t first = kRows;
    size_t previous = 0;
    std::string text;
    size_t units = 0;
    std::vector<SubtitleTextSpan> styles;
    for (size_t i = 0; i < lines.size(); ++i) {
      const auto end = lines[i].find_last_not_of(U' ');
      if (end == std::u32string::npos) {
        continue;
      }
      if (first == kRows) {
        first = i;
      } else {
        text.append(i - previous, '\n');
        units += i - previous;
      }
      previous = i;
      for (size_t column_index = 0; column_index <= end; ++column_index) {
        const auto c = lines[i][column_index];
        auto style = pens[i][column_index];
        if (style.flags || style.foreground || style.background) {
          style.start = units;
          style.end = units + 1;
          if (!styles.empty() && styles.back().end == units &&
              styles.back().flags == style.flags &&
              styles.back().foreground == style.foreground &&
              styles.back().background == style.background) {
            styles.back().end = style.end;
          } else {
            styles.push_back(style);
          }
        }
        ++units;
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
          SubtitleCue{.content = std::move(text),
                      .layout = layout,
                      .styles = std::move(styles)}));
    }
  }
};

bool SameCues(const SubtitleCues& lhs, const SubtitleCues& rhs) {
  return std::ranges::equal(lhs, rhs, [](const auto& a, const auto& b) {
    return std::get<std::string>(a->content) ==
               std::get<std::string>(b->content) &&
           a->layout == b->layout && a->styles == b->styles;
  });
}

}  // namespace

std::vector<uint8_t> ExtractCeaCaptions(std::span<const uint8_t> access_unit,
                                        CodecId codec,
                                        size_t nal_length_size) {
  const bool hevc = codec == CodecId::AVE_CODEC_ID_HEVC;
  if ((!hevc && codec != CodecId::AVE_CODEC_ID_H264) || nal_length_size > 4) {
    return {};
  }
  std::vector<uint8_t> out;
  const auto read_nal = [&](std::span<const uint8_t> nal) {
    const size_t header_size = hevc ? 2 : 1;
    if (nal.size() <= header_size) {
      return;
    }
    const auto type = hevc ? (nal.front() >> 1) & 63 : nal.front() & 31;
    if (hevc ? type != 39 && type != 40 : type != H264::kSei) {
      return;
    }
    const auto rbsp = H264::ParseRbsp(nal.subspan(header_size));
    std::span<const uint8_t> bytes(rbsp);
    while (bytes.size() > 1) {
      const auto message = ReadSeiValue(bytes);
      const auto size = ReadSeiValue(bytes);
      if (size > bytes.size()) {
        break;
      }
      if (message == 4) {
        ReadTriplets(bytes.first(size), out);
      }
      bytes = bytes.subspan(size);
    }
  };
  if (nal_length_size == 0) {
    for (const auto& nal : H264::FindNaluIndices(access_unit)) {
      read_nal(access_unit.subspan(nal.payload_start_offset, nal.payload_size));
    }
  } else {
    while (access_unit.size() >= nal_length_size) {
      size_t size = 0;
      for (const auto byte : access_unit.first(nal_length_size)) {
        size = (size << 8) | byte;
      }
      access_unit = access_unit.subspan(nal_length_size);
      if (size > access_unit.size()) {
        break;
      }
      read_nal(access_unit.first(size));
      access_unit = access_unit.subspan(size);
    }
  }
  return out;
}

void CeaServiceProbe::Add(CeaService service,
                          std::vector<CeaService>& discovered) {
  if (std::ranges::find(known_, service) == known_.end()) {
    known_.push_back(service);
    discovered.push_back(service);
  }
}

void CeaServiceProbe::ResetPacket() {
  packet_.clear();
  packet_size_ = 0;
}

std::vector<CeaService> CeaServiceProbe::Parse(
    std::span<const uint8_t> triplets) {
  std::vector<CeaService> discovered;
  for (; triplets.size() >= 3; triplets = triplets.subspan(3)) {
    if ((triplets[0] & 4) == 0) {
      continue;
    }
    const auto type = triplets[0] & 3U;
    const auto first = triplets[1];
    const auto second = triplets[2];
    if (type <= 1) {
      if ((first & 0x70) == 0x10 && (second & 0x7f) >= 0x20 &&
          std::popcount(first) % 2 == 1 && std::popcount(second) % 2 == 1) {
        Add({.digital = false, .number = type * 2 + ((first & 8) ? 2U : 1U)},
            discovered);
      }
      continue;
    }
    if (type == 3) {
      const auto words = first & 63U;
      packet_size_ = 2 * (words ? words : 64) - 1;
      packet_.assign(1, second);
    } else if (packet_size_ > packet_.size() &&
               packet_size_ - packet_.size() >= 2) {
      packet_.push_back(first);
      packet_.push_back(second);
    }
    if (packet_size_ == 0 || packet_.size() != packet_size_) {
      continue;
    }
    std::span<const uint8_t> blocks(packet_);
    std::vector<CeaService> services;
    while (!blocks.empty() && blocks.front()) {
      unsigned service = blocks.front() >> 5;
      const size_t size = blocks.front() & 31;
      size_t header_size = 1;
      if (service == 7) {
        if (blocks.size() < 2) {
          break;
        }
        service = blocks[1] & 63U;
        header_size = 2;
        if (service < 7) {
          break;
        }
      }
      if (!service || !size || size > blocks.size() - header_size) {
        break;
      }
      services.push_back({.digital = true, .number = service});
      blocks = blocks.subspan(header_size + size);
    }
    if (std::ranges::all_of(blocks, [](uint8_t value) { return value == 0; })) {
      for (const auto& service : services) {
        Add(service, discovered);
      }
    }
    ResetPacket();
  }
  return discovered;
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
      } else if (first == 0x12 || first == 0x13) {
        constexpr std::u32string_view kExtended1 =
            U"ÁÉÓÚÜü´¡*’—©℠•“”ÀÂÇÈÊËëÎÏïÔÙùÛ«»";
        constexpr std::u32string_view kExtended2 =
            U"ÃãÍÌìÒòÕõ{}\\^_|~ÄäÖöß¥¤│ÅåØø┌┐└┘";
        auto& screen = Current608();
        screen.Backspace();
        const auto table = first == 0x12 ? kExtended1 : kExtended2;
        const auto index = static_cast<size_t>(second - 0x20);
        if (index < table.size()) {
          screen.Put(table[index]);
        }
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

  bool Decode708(int service,
                 int type,
                 uint8_t first,
                 uint8_t second,
                 int64_t pts,
                 SubtitleTimeline& timeline) {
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
        DecodeService(bytes.first(size), pts, timeline);
        changed = true;
      }
      bytes = bytes.subspan(size);
    }
    packet_.clear();
    return changed;
  }

  bool AdvanceDelay(int64_t pts, SubtitleTimeline& timeline) {
    if (!deadline_ || *deadline_ > pts) {
      return false;
    }
    const auto time = *deadline_;
    ReleaseDelay(time, timeline);
    return Record(time, true, timeline);
  }

  std::optional<int64_t> Deadline() const { return deadline_; }

 private:
  struct Window {
    Screen screen;
    SubtitleTextSpan pen{};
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

  void ReleaseDelay(int64_t pts, SubtitleTimeline& timeline) {
    auto commands = std::exchange(delayed_, {});
    deadline_.reset();
    DecodeService(commands, pts, timeline);
  }

  void DecodeService(std::span<const uint8_t> bytes,
                     int64_t pts,
                     SubtitleTimeline& timeline) {
    while (!bytes.empty()) {
      const auto command = bytes;
      const uint8_t code = bytes.front();
      bytes = bytes.subspan(1);
      uint8_t extended = 0;
      size_t size = CommandSize(code);
      if (code == 0x10) {
        if (bytes.empty()) {
          return;
        }
        extended = bytes.front();
        bytes = bytes.subspan(1);
        size = 0;
        if (extended < 0x20) {
          size = extended / 8;
        } else if (extended >= 0x80 && extended <= 0x8f) {
          size = extended < 0x88 ? 4 : 5;
        } else if (extended >= 0x90 && extended <= 0x9f && !bytes.empty()) {
          size = 1U + (bytes.front() & 63);
        }
      }
      if (size > bytes.size()) {
        return;
      }
      const auto args = bytes.first(size);
      bytes = bytes.subspan(size);
      if (code == 0x8e) {
        if (deadline_) {
          ReleaseDelay(pts, timeline);
        }
      } else if (code == 0x8f) {
        delayed_.clear();
        deadline_.reset();
        Execute(code, args);
      } else if (deadline_) {
        const auto prefix = command.first(command.size() - bytes.size());
        if (prefix.size() <= 4096 - delayed_.size()) {
          delayed_.insert(delayed_.end(), prefix.begin(), prefix.end());
        }
      } else if (code == 0x8d) {
        const auto delay = args.front() * int64_t{100'000};
        if (delay > 0 && pts <= INT64_MAX - delay) {
          deadline_ = pts + delay;
        }
      } else if (code == 0x10) {
        char32_t glyph = 0;
        switch (extended) {
          case 0x20:
          case 0x21:
            glyph = U' ';
            break;
          case 0x25:
            glyph = U'…';
            break;
          case 0x2a:
            glyph = U'Š';
            break;
          case 0x2c:
            glyph = U'Œ';
            break;
          case 0x30:
            glyph = U'█';
            break;
          case 0x31:
            glyph = U'‘';
            break;
          case 0x32:
            glyph = U'’';
            break;
          case 0x33:
            glyph = U'“';
            break;
          case 0x34:
            glyph = U'”';
            break;
          case 0x35:
            glyph = U'•';
            break;
          case 0x39:
            glyph = U'™';
            break;
          case 0x3a:
            glyph = U'š';
            break;
          case 0x3c:
            glyph = U'œ';
            break;
          case 0x3d:
            glyph = U'℠';
            break;
          case 0x3f:
            glyph = U'Ÿ';
            break;
          case 0x76:
            glyph = U'⅛';
            break;
          case 0x77:
            glyph = U'⅜';
            break;
          case 0x78:
            glyph = U'⅝';
            break;
          case 0x79:
            glyph = U'⅞';
            break;
          default:
            break;
        }
        if (glyph) {
          auto& window = windows_[current_];
          window.screen.Put(glyph, window.pen);
        }
      } else {
        Execute(code, args);
      }
    }
  }

  static uint32_t PenColor(uint8_t encoded) {
    const auto opacity = encoded >> 6;
    const uint32_t alpha = opacity == 3 ? 0U : opacity == 2 ? 128U : 255U;
    const unsigned r = ((encoded >> 4) & 3) * 85U;
    const unsigned g = ((encoded >> 2) & 3) * 85U;
    const unsigned b = (encoded & 3) * 85U;
    return (alpha << 24) | (r << 16) | (g << 8) | b;
  }

  void Execute(uint8_t code, std::span<const uint8_t> args) {
    if ((code >= 0x20 && code <= 0x7f) || code >= 0xa0) {
      auto& window = windows_[current_];
      window.screen.Put(code == 0x7f ? U'♪' : code, window.pen);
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
        case 0x90:
          window.pen.flags =
              static_cast<uint8_t>(((args[1] & 0x80) ? kSubtitleItalic : 0) |
                                   ((args[1] & 0x40) ? kSubtitleUnderline : 0));
          break;
        case 0x91:
          window.pen.foreground = PenColor(args[0]);
          window.pen.background = PenColor(args[1]);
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
  std::vector<uint8_t> delayed_;
  std::optional<int64_t> deadline_;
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
  bool advanced = decoder_->AdvanceDelay(pts, timeline_);
  bool changed = false;
  while (triplets.size() >= 3) {
    const int type = triplets[0] & 3;
    if ((triplets[0] & 4) != 0) {
      changed |= digital_ ? decoder_->Decode708(service_, type, triplets[1],
                                                triplets[2], pts, timeline_)
                          : decoder_->Decode608(service_, type, triplets[1],
                                                triplets[2]);
    }
    triplets = triplets.subspan(3);
  }
  if (changed) {
    advanced |= decoder_->Record(pts, digital_, timeline_);
  }
  return advanced || (changed && decoder_->Deadline().has_value());
}

void CeaCaption::Reset() {
  decoder_ = std::make_unique<Decoder>();
  timeline_ = SubtitleTimeline();
}

SubtitleSnapshot CeaCaption::At(int64_t pts) {
  decoder_->AdvanceDelay(pts, timeline_);
  auto snapshot = timeline_.At(pts);
  if (const auto deadline = decoder_->Deadline();
      deadline && (!snapshot.next_us || *deadline < *snapshot.next_us)) {
    snapshot.next_us = deadline;
  }
  return snapshot;
}

}  // namespace ave::media
