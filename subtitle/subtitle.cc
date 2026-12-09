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
                           std::optional<SubtitleLayout> layout) {
  if (start >= end || text.empty() || text.size() > 65536 || count_ >= 100000 ||
      bytes_ + text.size() > 8 * 1024 * 1024 || !ValidText(text)) {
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
  for (const auto& existing : starts) {
    if (std::get<std::string>(existing->content) == text &&
        existing->layout == layout &&
        std::ranges::find(last->second.ends, existing) !=
            last->second.ends.end()) {
      return true;
    }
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
  auto cue = std::make_shared<SubtitleCue>(
      SubtitleCue{.content = std::string(text), .layout = layout});
  starts.push_back(cue);
  last->second.ends.push_back(cue);
  bytes_ += text.size();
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
    if (!timeline->Add(*start, *end, text)) {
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

std::string WebVttPlainText(std::string_view payload) {
  std::string output;
  output.reserve(payload.size());
  constexpr std::array<std::pair<std::string_view, std::string_view>, 6>
      entities{{{"&amp;", "&"},
                {"&lt;", "<"},
                {"&gt;", ">"},
                {"&nbsp;", "\xc2\xa0"},
                {"&lrm;", "\xe2\x80\x8e"},
                {"&rlm;", "\xe2\x80\x8f"}}};
  while (!payload.empty()) {
    if (payload.front() == '<') {
      const auto end = payload.find_first_of(">\n<", 1);
      if (end != payload.npos && payload[end] == '>') {
        payload.remove_prefix(end + 1);
        continue;
      }
    }
    if (payload.front() == '&') {
      const auto entity = std::ranges::find_if(entities, [&](const auto& item) {
        return payload.starts_with(item.first);
      });
      if (entity != std::end(entities)) {
        output.append(entity->second);
        payload.remove_prefix(entity->first.size());
        continue;
      }
    }
    output += payload.front();
    payload.remove_prefix(1);
  }
  return output;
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
      if (!timeline.Add(start_media, end_media, WebVttPlainText(text),
                        layout)) {
        return false;
      }
      any = true;
    }
  }
  return any;
}
}  // namespace ave::media
