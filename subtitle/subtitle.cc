#include "subtitle.h"

#include <algorithm>
#include <array>

#include "base/byte_utils.h"

namespace ave::media {
namespace {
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
  if (input.size() > 8 * 1024 * 1024) {
    return {};
  }
  if (input.starts_with("\xef\xbb\xbf")) {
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
std::string_view Tx3gText(std::string_view sample) {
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
  if (sample.starts_with("\xef\xbb\xbf")) {
    sample.remove_prefix(3);
  }
  return sample;
}

std::vector<std::string_view> Mp4WebVttPayloads(std::string_view sample) {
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

  std::vector<std::string_view> cues;
  while (!sample.empty()) {
    std::string_view type, cue;
    if (!take_box(sample, type, cue)) {
      return {};
    }
    if (type != "vttc") {
      continue;
    }
    while (!cue.empty()) {
      std::string_view child_type, payload;
      if (!take_box(cue, child_type, payload)) {
        return {};
      }
      if (child_type == "payl" && !payload.empty()) {
        cues.push_back(payload);
      }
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

std::shared_ptr<SubtitleTimeline> ParseWebVtt(std::string_view input) {
  if (input.size() > 8 * 1024 * 1024) {
    return {};
  }
  if (input.starts_with("\xef\xbb\xbf")) {
    input.remove_prefix(3);
  }
  const auto header = ReadLine(input);
  if (header != "WEBVTT" && !header.starts_with("WEBVTT ") &&
      !header.starts_with("WEBVTT\t")) {
    return {};
  }
  while (!input.empty() && !ReadLine(input).empty()) {
    // Skip header metadata before the first blank line.
  }
  auto timeline = std::make_shared<SubtitleTimeline>();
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
      return {};
    }
    auto start = timing.substr(0, arrow);
    auto end = timing.substr(arrow + 3);
    const auto start_last = start.find_last_not_of(" \t");
    const auto end_first = end.find_first_not_of(" \t");
    if (start_last == start.npos || end_first == end.npos) {
      return {};
    }
    start = start.substr(0, start_last + 1);
    end.remove_prefix(end_first);
    end = end.substr(0, end.find_first_of(" \t"));
    const auto start_us = WebVttTimestamp(start);
    const auto end_us = WebVttTimestamp(end);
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
    if (!start_us || !end_us ||
        !timeline->Add(*start_us, *end_us, WebVttPlainText(text))) {
      return {};
    }
    any = true;
  }
  return any ? timeline : nullptr;
}
}  // namespace ave::media
