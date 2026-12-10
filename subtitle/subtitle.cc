#include "subtitle.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <memory>

#include <libxml/encoding.h>
#include <libxml/tree.h>

#include "base/byte_utils.h"

namespace ave::media {
namespace {
constexpr size_t kMaxSubtitleTextBytes = 8 * 1024 * 1024;
constexpr std::string_view kUtf16BeBom = "\xfe\xff";
constexpr std::string_view kUtf16LeBom = "\xff\xfe";

bool HasUtf16Bom(std::string_view input) {
  return input.starts_with(kUtf16BeBom) || input.starts_with(kUtf16LeBom);
}

std::string DecodeUtf16(std::string_view input) {
  const auto encoding = input.starts_with(kUtf16BeBom)
                            ? XML_CHAR_ENCODING_UTF16BE
                            : XML_CHAR_ENCODING_UTF16LE;
  input.remove_prefix(kUtf16BeBom.size());
  if (input.empty() || input.size() > kMaxSubtitleTextBytes ||
      input.size() % 2 != 0) {
    return {};
  }

  xmlCharEncodingHandler* raw_handler = nullptr;
  if (xmlLookupCharEncodingHandler(encoding, &raw_handler) != XML_ERR_OK) {
    return {};
  }
  const std::unique_ptr<xmlCharEncodingHandler, decltype(&xmlCharEncCloseFunc)>
      handler(raw_handler, xmlCharEncCloseFunc);
  const std::unique_ptr<xmlBuffer, decltype(&xmlBufferFree)> source(
      xmlBufferCreateSize(input.size()), xmlBufferFree);
  const std::unique_ptr<xmlBuffer, decltype(&xmlBufferFree)> output(
      xmlBufferCreate(), xmlBufferFree);
  if (!source || !output ||
      xmlBufferAdd(source.get(), reinterpret_cast<const xmlChar*>(input.data()),
                   static_cast<int>(input.size())) != 0 ||
      xmlCharEncInFunc(handler.get(), output.get(), source.get()) < 0 ||
      xmlBufferLength(source.get()) != 0) {
    return {};
  }
  return {reinterpret_cast<const char*>(xmlBufferContent(output.get())),
          static_cast<size_t>(xmlBufferLength(output.get()))};
}

bool ValidText(std::string_view text) {
  for (size_t i = 0; i < text.size();) {
    const auto c = static_cast<uint8_t>(text[i++]);
    if (c == 0) {
      return false;
    }
    if (c < 128) {
      continue;
    }
    if (c < 0xc2 || c > 0xf4) {
      return false;
    }
    const size_t n = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
    if (n > text.size() - i) {
      return false;
    }
    const auto first = static_cast<uint8_t>(text[i]);
    if ((c == 0xe0 && first < 0xa0) || (c == 0xed && first >= 0xa0) ||
        (c == 0xf0 && first < 0x90) || (c == 0xf4 && first >= 0x90)) {
      return false;
    }
    for (size_t j = 0; j < n; ++j) {
      if ((static_cast<uint8_t>(text[i++]) & 0xc0) != 0x80) {
        return false;
      }
    }
  }
  return true;
}

std::optional<int64_t> Time(std::string_view s) {
  while (s.starts_with(' ')) {
    s.remove_prefix(1);
  }
  while (s.ends_with(' ')) {
    s.remove_suffix(1);
  }
  if (s.size() != 12 || s[2] != ':' || s[5] != ':' ||
      (s[8] != ',' && s[8] != '.')) {
    return {};
  }
  auto number = [&](size_t at, size_t length) {
    int value = 0;
    for (char c : s.substr(at, length)) {
      if (c < '0' || c > '9') {
        return -1;
      }
      value = value * 10 + c - '0';
    }
    return value;
  };
  int h = number(0, 2), m = number(3, 2), sec = number(6, 2), ms = number(9, 3);
  if (h < 0 || m < 0 || m >= 60 || sec < 0 || sec >= 60 || ms < 0) {
    return {};
  }
  return (((h * 60LL + m) * 60 + sec) * 1000 + ms) * 1000;
}
std::string_view ReadLine(std::string_view& input) {
  const auto end = input.find('\n');
  auto line = input.substr(0, end);
  input.remove_prefix(end == input.npos ? input.size() : end + 1);
  if (line.ends_with('\r')) {
    line.remove_suffix(1);
  }
  return line;
}

std::optional<int64_t> WebVttTimestamp(std::string_view text) {
  const auto second_colon = text.rfind(':');
  if (second_colon == text.npos || text.find('.') == text.npos ||
      text.find('.') + 4 != text.size()) {
    return {};
  }
  if (text.size() == 9 || text.size() == 12) {
    return Time(text.size() == 9 ? "00:" + std::string(text)
                                 : std::string(text));
  }
  return {};
}
std::optional<float> WebVttPercentage(std::string_view value) {
  if (!value.ends_with('%')) {
    return {};
  }
  value.remove_suffix(1);
  if (value.empty() || value.find_first_not_of("0123456789.") != value.npos) {
    return {};
  }
  float percentage = 0;
  const auto* end = value.data() + value.size();
  const auto result = std::from_chars(value.data(), end, percentage);
  if (result.ec != std::errc{} || result.ptr != end || percentage > 100) {
    return {};
  }
  return percentage / 100;
}

std::optional<SubtitleLayout> WebVttLayout(std::string_view settings) {
  using Anchor = SubtitleLayout::Anchor;
  SubtitleLayout layout{.x = 0.5F,
                        .y = 0.94F,
                        .width = 1,
                        .height = 0,
                        .horizontal = Anchor::kMiddle,
                        .vertical = Anchor::kEnd};
  std::optional<float> position;
  std::optional<Anchor> position_anchor;
  float auto_position = 0.5F;
  Anchor text_anchor = Anchor::kMiddle;
  bool positioned = false;
  while (!settings.empty()) {
    const auto start = settings.find_first_not_of(" \t");
    if (start == settings.npos) {
      break;
    }
    settings.remove_prefix(start);
    const auto token = settings.substr(0, settings.find_first_of(" \t"));
    settings.remove_prefix(token.size());
    const auto colon = token.find(':');
    if (colon == token.npos) {
      continue;
    }
    const auto key = token.substr(0, colon);
    const auto value = token.substr(colon + 1);
    const auto comma = value.find(',');
    const auto percentage = WebVttPercentage(value.substr(0, comma));
    const auto anchor =
        comma == value.npos ? std::string_view() : value.substr(comma + 1);
    if (key == "vertical" && (value == "rl" || value == "lr")) {
      return {};
    }
    if (key == "align") {
      if (value == "left" || value == "start") {
        text_anchor = Anchor::kStart;
        auto_position = value == "left" ? 0 : 0.5F;
      } else if (value == "right" || value == "end") {
        text_anchor = Anchor::kEnd;
        auto_position = value == "right" ? 1 : 0.5F;
      } else if (value == "center") {
        text_anchor = Anchor::kMiddle;
        auto_position = 0.5F;
      }
    } else if (percentage && key == "line") {
      layout.y = *percentage;
      layout.vertical = anchor == "end"      ? Anchor::kEnd
                        : anchor == "center" ? Anchor::kMiddle
                                             : Anchor::kStart;
      positioned = true;
    } else if (percentage && key == "position") {
      position = percentage;
      if (anchor == "line-left") {
        position_anchor = Anchor::kStart;
      } else if (anchor == "line-right") {
        position_anchor = Anchor::kEnd;
      } else if (anchor == "center") {
        position_anchor = Anchor::kMiddle;
      }
      positioned = true;
    } else if (percentage && key == "size" && comma == value.npos) {
      layout.width = *percentage;
      positioned = true;
    }
  }
  if (!positioned) {
    return {};
  }
  layout.x = position.value_or(auto_position);
  layout.horizontal = position_anchor.value_or(text_anchor);
  const float max_width = layout.horizontal == Anchor::kStart ? 1 - layout.x
                          : layout.horizontal == Anchor::kEnd
                              ? layout.x
                              : 2 * std::min(layout.x, 1 - layout.x);
  layout.width = std::min(layout.width, max_width);
  return layout;
}
}  // namespace

bool SubtitleTimeline::Add(int64_t start,
                           int64_t end,
                           std::string_view text,
                           std::optional<SubtitleLayout> layout,
                           std::vector<SubtitleTextSpan> styles) {
  if (text.empty() || text.size() > 65536 || !ValidText(text)) {
    return false;
  }
  if (styles.size() > 256) {
    return false;
  }
  const auto size = text.size() + styles.size() * sizeof(SubtitleTextSpan);
  return AddCue(start, end,
                {.content = std::string(text),
                 .layout = layout,
                 .styles = std::move(styles)},
                size);
}

bool SubtitleTimeline::AddBitmap(int64_t start,
                                 int64_t end,
                                 SubtitleBitmap bitmap,
                                 SubtitleLayout layout) {
  const auto size = bitmap.pixels.size();
  return AddCue(start, end, {.content = std::move(bitmap), .layout = layout},
                size);
}

bool SubtitleTimeline::AddCue(int64_t start,
                              int64_t end,
                              SubtitleCue cue,
                              size_t size) {
  constexpr size_t kMaxCueBytes = 32 * 1024 * 1024;
  if (start >= end || count_ >= 100000 || size > kMaxCueBytes - bytes_) {
    return false;
  }
  // Split an interval without changing the overlap count at that instant.
  auto boundary = [&](int64_t t) {
    auto [it, inserted] = events_.try_emplace(t);
    if (inserted && it != events_.begin()) {
      it->second.active_intervals = std::prev(it)->second.active_intervals;
    }
    return it;
  };
  auto first = boundary(start);
  auto last = boundary(end);
  auto& starts = first->second.starts;
  if (const auto* text = std::get_if<std::string>(&cue.content)) {
    for (const auto& existing : starts) {
      const auto* previous = std::get_if<std::string>(&existing->content);
      if (previous && *previous == *text && existing->layout == cue.layout &&
          existing->styles == cue.styles &&
          std::ranges::find(last->second.ends, existing) !=
              last->second.ends.end()) {
        return true;
      }
    }
  } else if (std::ranges::any_of(starts, [&](const auto& existing) {
               return std::holds_alternative<SubtitleBitmap>(
                          existing->content) &&
                      existing->layout == cue.layout &&
                      std::ranges::find(last->second.ends, existing) !=
                          last->second.ends.end();
             })) {
    return true;
  }
  for (auto it = first; it != last; ++it) {
    if (it->second.active_intervals >= 64) {
      if (first->second.starts.empty() && first->second.ends.empty() &&
          !first->second.replacement) {
        events_.erase(first);
      }
      if (last->second.starts.empty() && last->second.ends.empty() &&
          !last->second.replacement) {
        events_.erase(last);
      }
      return false;
    }
  }
  for (auto it = first; it != last; ++it) {
    ++it->second.active_intervals;
  }
  auto shared = std::make_shared<SubtitleCue>(std::move(cue));
  starts.push_back(shared);
  last->second.ends.push_back(shared);
  bytes_ += size;
  ++count_;
  checkpoints_.erase(checkpoints_.lower_bound(start), checkpoints_.end());
  return true;
}
void SubtitleTimeline::Replace(int64_t time, SubtitleCues cues) {
  events_[time].replacement = std::move(cues);
  checkpoints_.erase(checkpoints_.lower_bound(time), checkpoints_.end());
}
SubtitleSnapshot SubtitleTimeline::At(int64_t time) const {
  SubtitleSnapshot snapshot;
  auto event = events_.begin();
  auto checkpoint = checkpoints_.upper_bound(time);
  if (checkpoint != checkpoints_.begin()) {
    --checkpoint;
    snapshot.cues = checkpoint->second;
    event = events_.upper_bound(checkpoint->first);
  }
  unsigned steps = 0;
  for (; event != events_.end() && event->first <= time; ++event) {
    const auto& e = event->second;
    if (e.replacement) {
      snapshot.cues = *e.replacement;
    }
    for (const auto& cue : e.ends) {
      std::erase(snapshot.cues, cue);
    }
    snapshot.cues.insert(snapshot.cues.end(), e.starts.begin(), e.starts.end());
    if (++steps % 128 == 0 && snapshot.cues.size() <= 64) {
      checkpoints_[event->first] = snapshot.cues;
    }
  }
  if (event != events_.end()) {
    snapshot.next_us = event->first;
  }
  return snapshot;
}
std::shared_ptr<SubtitleTimeline> ParseSubRip(std::string_view input) {
  if (input.size() > kMaxSubtitleTextBytes) {
    return {};
  }
  std::string decoded;
  if (HasUtf16Bom(input)) {
    decoded = DecodeUtf16(input);
    if (decoded.empty() || decoded.size() > kMaxSubtitleTextBytes) {
      return {};
    }
    input = decoded;
  } else if (input.starts_with("\xef\xbb\xbf")) {
    input.remove_prefix(3);
  }
  auto timeline = std::make_shared<SubtitleTimeline>();
  bool any = false;
  while (!input.empty()) {
    auto timing = ReadLine(input);
    if (timing.empty()) {
      continue;
    }
    if (timing.find_first_not_of("0123456789") == timing.npos) {
      timing = ReadLine(input);
    }
    auto arrow = timing.find("-->");
    if (arrow == timing.npos) {
      return {};
    }
    auto start = Time(timing.substr(0, arrow)),
         end = Time(timing.substr(arrow + 3));
    if (!start || !end) {
      return {};
    }
    std::string text;
    while (!input.empty()) {
      auto part = ReadLine(input);
      if (part.empty()) {
        break;
      }
      if (!text.empty()) {
        text += '\n';
      }
      text += part;
    }
    if (!AddSubtitleMarkup(*timeline, text, *start, *end, {}, false)) {
      return {};
    }
    any = true;
  }
  return any ? timeline : nullptr;
}
std::string Tx3gText(std::string_view sample) {
  if (sample.size() < 2) {
    return {};
  }
  const auto length =
      base::U16_AT(reinterpret_cast<const uint8_t*>(sample.data()));
  sample.remove_prefix(2);
  if (length > sample.size()) {
    return {};
  }
  sample = sample.substr(0, length);
  if (HasUtf16Bom(sample)) {
    return DecodeUtf16(sample);
  }
  if (sample.starts_with("\xef\xbb\xbf")) {
    sample.remove_prefix(3);
  }
  return std::string(sample);
}

bool AddTx3g(SubtitleTimeline& timeline,
             std::string_view sample,
             int64_t start,
             int64_t end) {
  const auto text = Tx3gText(sample);
  if (text.empty()) {
    return false;
  }
  const auto length =
      base::U16_AT(reinterpret_cast<const uint8_t*>(sample.data()));
  sample.remove_prefix(2 + length);
  const auto units = SubtitleUtf16Length(text);
  std::vector<SubtitleTextSpan> styles;
  while (sample.size() >= 8) {
    const auto* data = reinterpret_cast<const uint8_t*>(sample.data());
    const size_t size = base::U32_AT(data);
    if (size < 8 || size > sample.size()) {
      break;
    }
    if (sample.substr(4, 4) == "styl" && size >= 10) {
      size_t count = base::U16_AT(data + 8);
      count = std::min({count, (size - 10) / 12, 256 - styles.size()});
      for (size_t i = 0; i < count; ++i) {
        const auto* entry = data + 10 + i * 12;
        const size_t first = base::U16_AT(entry);
        const size_t last = std::min<size_t>(base::U16_AT(entry + 2), units);
        if (first < last) {
          const auto rgba = base::U32_AT(entry + 8);
          styles.push_back({.start = first,
                            .end = last,
                            .flags = static_cast<uint8_t>(entry[6] & 7),
                            .foreground = (rgba >> 8) | (rgba << 24)});
        }
      }
    }
    sample.remove_prefix(size);
  }
  return timeline.Add(start, end, text, {}, std::move(styles));
}

std::vector<WebVttCue> Mp4WebVttCues(std::string_view sample) {
  const auto take_box = [](std::string_view& bytes, std::string_view& type,
                           std::string_view& payload) {
    if (bytes.size() < 8) {
      return false;
    }
    const auto* data = reinterpret_cast<const uint8_t*>(bytes.data());
    size_t header = 8;
    uint64_t size = base::U32_AT(data);
    if (size == 1 && bytes.size() >= 16) {
      header = 16;
      size = base::U64_AT(data + 8);
    } else if (size == 0) {
      size = bytes.size();
    }
    if (size < header || size > bytes.size()) {
      return false;
    }
    type = bytes.substr(4, 4);
    payload = bytes.substr(header, static_cast<size_t>(size) - header);
    bytes.remove_prefix(static_cast<size_t>(size));
    return true;
  };

  std::vector<WebVttCue> cues;
  while (!sample.empty()) {
    std::string_view type, cue;
    if (!take_box(sample, type, cue)) {
      return {};
    }
    if (type != "vttc") {
      continue;
    }
    WebVttCue parsed;
    while (!cue.empty()) {
      std::string_view child_type, payload;
      if (!take_box(cue, child_type, payload)) {
        return {};
      }
      if (child_type == "payl") {
        parsed.payload = payload;
      } else if (child_type == "sttg") {
        parsed.layout = WebVttLayout(payload);
      }
    }
    if (!parsed.payload.empty()) {
      cues.push_back(parsed);
    }
  }
  return cues;
}

size_t SubtitleUtf16Length(std::string_view text) {
  size_t length = 0;
  for (const auto raw : text) {
    const auto c = static_cast<uint8_t>(raw);
    if ((c & 0xc0) != 0x80) {
      length += c >= 0xf0 ? 2 : 1;
    }
  }
  return length;
}

std::optional<uint32_t> SubtitleColor(std::string_view value) {
  constexpr std::array<std::pair<std::string_view, uint32_t>, 9> kColors{{
      {"white", 0xffffffff},
      {"black", 0xff000000},
      {"red", 0xffff0000},
      {"lime", 0xff00ff00},
      {"green", 0xff008000},
      {"blue", 0xff0000ff},
      {"yellow", 0xffffff00},
      {"cyan", 0xff00ffff},
      {"magenta", 0xffff00ff},
  }};
  if (value == "transparent") {
    return 0;
  }
  if (!value.starts_with('#')) {
    const auto match = std::ranges::find(
        kColors, value, &std::pair<std::string_view, uint32_t>::first);
    return match == kColors.end() ? std::nullopt : std::optional(match->second);
  }
  value.remove_prefix(1);
  if (value.size() != 6 && value.size() != 8) {
    return {};
  }
  uint32_t color = 0;
  const auto* end = value.data() + value.size();
  const auto result = std::from_chars(value.data(), end, color, 16);
  if (result.ec != std::errc{} || result.ptr != end) {
    return {};
  }
  return value.size() == 6 ? color | 0xff000000 : (color >> 8) | (color << 24);
}

namespace {
std::string ParseMarkup(std::string_view payload,
                        bool webvtt,
                        std::vector<SubtitleTextSpan>& styles) {
  struct Tag {
    std::string_view name;
    SubtitleTextSpan style;
  };
  std::vector<Tag> open;
  std::string output;
  output.reserve(payload.size());
  size_t units = 0;
  constexpr std::array<std::pair<std::string_view, std::string_view>, 6>
      entities{{{"&amp;", "&"},
                {"&lt;", "<"},
                {"&gt;", ">"},
                {"&nbsp;", "\xc2\xa0"},
                {"&lrm;", "\xe2\x80\x8e"},
                {"&rlm;", "\xe2\x80\x8f"}}};
  const auto close = [&](Tag& tag) {
    if (tag.style.start < units && styles.size() < 256) {
      tag.style.end = units;
      styles.push_back(tag.style);
    }
  };
  while (!payload.empty()) {
    if (payload.front() == '<') {
      const auto end = payload.find_first_of(">\n<", 1);
      if (end != payload.npos && payload[end] == '>') {
        auto body = payload.substr(1, end - 1);
        const bool closing = body.starts_with('/');
        if (closing) {
          body.remove_prefix(1);
        }
        const auto name = body.substr(0, body.find_first_of(" .\t/"));
        SubtitleTextSpan style{.start = units, .end = units};
        if (name == "b") {
          style.flags = kSubtitleBold;
        } else if (name == "i") {
          style.flags = kSubtitleItalic;
        } else if (name == "u") {
          style.flags = kSubtitleUnderline;
        } else if (name == "font" && body.find("color=") != body.npos) {
          auto color = body.substr(body.find("color=") + 6);
          if (color.starts_with('"') || color.starts_with('\'')) {
            const auto delim = color.front();
            color.remove_prefix(1);
            color = color.substr(0, color.find(delim));
          }
          style.foreground = SubtitleColor(color);
        } else if (name == "c" && body.starts_with("c.")) {
          body.remove_prefix(2);
          while (!body.empty()) {
            const auto dot = body.find('.');
            const auto label = body.substr(0, dot);
            if (label.starts_with("bg_")) {
              style.background = SubtitleColor(label.substr(3));
            } else if (auto color = SubtitleColor(label)) {
              style.foreground = color;
            }
            body.remove_prefix(dot == body.npos ? body.size() : dot + 1);
          }
        }
        if (closing) {
          const auto match =
              std::ranges::find(open.rbegin(), open.rend(), name, &Tag::name);
          if (match != open.rend()) {
            close(*match);
            open.erase(std::prev(match.base()));
          }
        } else if (name == "br") {
          output += '\n';
          ++units;
        } else if (open.size() < 64 &&
                   (style.flags || style.foreground || style.background)) {
          open.push_back({.name = name, .style = style});
        }
        if (webvtt || name == "b" || name == "i" || name == "u" ||
            name == "br" || name == "font") {
          payload.remove_prefix(end + 1);
          continue;
        }
      }
    }
    if (payload.front() == '&') {
      const auto entity = std::ranges::find_if(entities, [&](const auto& item) {
        return payload.starts_with(item.first);
      });
      if (entity != entities.end()) {
        output.append(entity->second);
        units += SubtitleUtf16Length(entity->second);
        payload.remove_prefix(entity->first.size());
        continue;
      }
    }
    const auto c = static_cast<uint8_t>(payload.front());
    if ((c & 0xc0) != 0x80) {
      units += c >= 0xf0 ? 2 : 1;
    }
    output += payload.front();
    payload.remove_prefix(1);
  }
  for (auto& tag : open) {
    close(tag);
  }
  std::ranges::reverse(styles);
  return output;
}
}  // namespace

std::string WebVttPlainText(std::string_view payload) {
  std::vector<SubtitleTextSpan> styles;
  return ParseMarkup(payload, true, styles);
}

bool AddSubtitleMarkup(SubtitleTimeline& timeline,
                       std::string_view payload,
                       int64_t start,
                       int64_t end,
                       std::optional<SubtitleLayout> layout,
                       bool webvtt) {
  std::vector<SubtitleTextSpan> styles;
  auto text = ParseMarkup(payload, webvtt, styles);
  return timeline.Add(start, end, text, layout, std::move(styles));
}

std::optional<WebVttTimestampMap> ReadWebVttTimestampMap(
    std::string_view input) {
  ReadLine(input);
  while (!input.empty()) {
    auto line = ReadLine(input);
    if (line.empty()) {
      break;
    }
    constexpr std::string_view kMap = "X-TIMESTAMP-MAP=";
    if (!line.starts_with(kMap)) {
      continue;
    }
    line.remove_prefix(kMap.size());
    std::optional<int64_t> local;
    std::optional<uint64_t> ticks;
    while (!line.empty()) {
      const auto comma = line.find(',');
      auto field = line.substr(0, comma);
      line.remove_prefix(comma == line.npos ? line.size() : comma + 1);
      const auto start = field.find_first_not_of(" \t");
      if (start == field.npos) {
        continue;
      }
      field.remove_prefix(start);
      if (field.starts_with("LOCAL:")) {
        local = WebVttTimestamp(field.substr(6));
      } else if (field.starts_with("MPEGTS:")) {
        field.remove_prefix(7);
        uint64_t value = 0;
        const auto* end = field.data() + field.size();
        const auto parsed = std::from_chars(field.data(), end, value);
        if (parsed.ec == std::errc{} && parsed.ptr == end &&
            value < (1ULL << 33)) {
          ticks = value;
        }
      }
    }
    if (local && ticks) {
      return WebVttTimestampMap{
          .local_us = *local,
          .transport_us = static_cast<int64_t>(*ticks * 100 / 9)};
    }
    break;
  }
  return {};
}

std::shared_ptr<SubtitleTimeline> ParseWebVtt(std::string_view input) {
  auto timeline = std::make_shared<SubtitleTimeline>();
  return AddWebVtt(*timeline, input, 0) ? timeline : nullptr;
}

bool AddWebVtt(SubtitleTimeline& timeline,
               std::string_view input,
               int64_t time_offset_us) {
  if (input.size() > 8 * 1024 * 1024) {
    return false;
  }
  if (input.starts_with("\xef\xbb\xbf")) {
    input.remove_prefix(3);
  }
  const auto header = ReadLine(input);
  if (header != "WEBVTT" && !header.starts_with("WEBVTT ") &&
      !header.starts_with("WEBVTT\t")) {
    return false;
  }
  while (!input.empty() && !ReadLine(input).empty()) {
    // Skip header metadata before the first blank line.
  }
  bool any = false;
  while (!input.empty()) {
    auto timing = ReadLine(input);
    if (timing.empty()) {
      continue;
    }
    if (timing == "STYLE" || timing == "REGION" || timing == "NOTE" ||
        timing.starts_with("NOTE ") || timing.starts_with("NOTE\t")) {
      while (!input.empty() && !ReadLine(input).empty()) {
      }
      continue;
    }
    if (timing.find("-->") == timing.npos) {
      timing = ReadLine(input);
    }
    const auto arrow = timing.find("-->");
    if (arrow == timing.npos) {
      return false;
    }
    auto start = timing.substr(0, arrow);
    auto end = timing.substr(arrow + 3);
    const auto start_last = start.find_last_not_of(" \t");
    const auto end_first = end.find_first_not_of(" \t");
    if (start_last == start.npos || end_first == end.npos) {
      return false;
    }
    start = start.substr(0, start_last + 1);
    end.remove_prefix(end_first);
    const auto settings_at = end.find_first_of(" \t");
    const auto start_us = WebVttTimestamp(start);
    const auto end_us = WebVttTimestamp(end.substr(0, settings_at));
    const auto layout = settings_at == end.npos
                            ? std::nullopt
                            : WebVttLayout(end.substr(settings_at));
    std::string text;
    while (!input.empty()) {
      const auto line = ReadLine(input);
      if (line.empty()) {
        break;
      }
      if (!text.empty()) {
        text += '\n';
      }
      text.append(line);
    }
    if (!start_us || !end_us || *end_us <= *start_us ||
        time_offset_us > INT64_MAX - *end_us) {
      return false;
    }
    const auto start_media = std::max<int64_t>(0, *start_us + time_offset_us);
    const auto end_media = *end_us + time_offset_us;
    if (start_media < end_media) {
      if (!AddSubtitleMarkup(timeline, text, start_media, end_media, layout,
                             true)) {
        return false;
      }
      any = true;
    }
  }
  return any;
}
}  // namespace ave::media
