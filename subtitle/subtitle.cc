#include "subtitle.h"

#include <algorithm>
#include <charconv>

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
}  // namespace

bool SubtitleTimeline::Add(int64_t start, int64_t end, std::string_view text) {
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
      SubtitleCue{.content = std::string(text), .layout = {}});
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
  auto line = [&] {
    auto pos = input.find('\n');
    auto result = input.substr(0, pos);
    input.remove_prefix(pos == input.npos ? input.size() : pos + 1);
    if (result.ends_with('\r')) {
      result.remove_suffix(1);
    }
    return result;
  };
  auto timeline = std::make_shared<SubtitleTimeline>();
  bool any = false;
  while (!input.empty()) {
    auto timing = line();
    if (timing.empty()) {
      continue;
    }
    if (timing.find_first_not_of("0123456789") == timing.npos) {
      timing = line();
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
      auto part = line();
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
}  // namespace ave::media
