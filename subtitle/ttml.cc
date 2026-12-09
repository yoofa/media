#include "subtitle.h"

#include <algorithm>
#include <charconv>
#include <cmath>

#include "tinyxml2.h"

namespace ave::media {
namespace {
using tinyxml2::XMLElement;

std::string_view LocalName(std::string_view name) {
  const auto colon = name.find(':');
  return colon == name.npos ? name : name.substr(colon + 1);
}

std::string_view Attribute(const XMLElement& element, std::string_view local) {
  for (const auto* attr = element.FirstAttribute(); attr; attr = attr->Next()) {
    if (LocalName(attr->Name()) == local) {
      return attr->Value();
    }
  }
  return {};
}

bool IsSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

std::string_view Trim(std::string_view text) {
  while (!text.empty() && IsSpace(text.front())) {
    text.remove_prefix(1);
  }
  while (!text.empty() && IsSpace(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

template <typename T>
std::optional<T> Number(std::string_view text) {
  T value = 0;
  if (text.empty()) {
    return {};
  }
  const auto* end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, value);
  if (result.ec != std::errc{} || result.ptr != end) {
    return {};
  }
  return value;
}

std::optional<int64_t> Time(std::string_view text) {
  const auto colon = text.find(':');
  double seconds = 0;
  if (colon != text.npos) {
    const auto minutes_end = text.find(':', colon + 1);
    if (minutes_end == text.npos) {
      return {};
    }
    const auto hours = Number<int>(text.substr(0, colon));
    const auto minutes =
        Number<int>(text.substr(colon + 1, minutes_end - colon - 1));
    const auto rest = Number<double>(text.substr(minutes_end + 1));
    if (!hours || !minutes || !rest || *hours < 0 || *minutes < 0 ||
        *minutes >= 60 || *rest < 0 || *rest >= 60) {
      return {};
    }
    seconds = static_cast<double>(*hours) * 3600 + *minutes * 60 + *rest;
  } else {
    const auto unit = text.find_first_not_of("0123456789.");
    if (unit == text.npos) {
      return {};
    }
    const auto value = Number<double>(text.substr(0, unit));
    if (!value) {
      return {};
    }
    const auto suffix = text.substr(unit);
    if (suffix == "ms") {
      seconds = *value / 1000;
    } else if (suffix == "s") {
      seconds = *value;
    } else if (suffix == "m") {
      seconds = *value * 60;
    } else if (suffix == "h") {
      seconds = *value * 3600;
    } else {
      return {};
    }
  }
  if (!std::isfinite(seconds) || seconds < 0 || seconds > 1000000000) {
    return {};
  }
  return static_cast<int64_t>(std::llround(seconds * 1000000));
}

std::optional<std::pair<float, float>> PercentPair(std::string_view text) {
  text = Trim(text);
  const auto separator = text.find_first_of(" \t\n\r");
  if (separator == text.npos) {
    return {};
  }
  auto first = text.substr(0, separator);
  auto second = Trim(text.substr(separator));
  if (!first.ends_with('%') || !second.ends_with('%')) {
    return {};
  }
  first.remove_suffix(1);
  second.remove_suffix(1);
  const auto x = Number<float>(first), y = Number<float>(second);
  if (!x || !y || !std::isfinite(*x) || !std::isfinite(*y) || *x < 0 ||
      *y < 0 || *x > 100 || *y > 100) {
    return {};
  }
  return std::pair{*x / 100, *y / 100};
}

using Regions = std::map<std::string_view, SubtitleLayout>;

void ReadRegions(const XMLElement& element, Regions& regions) {
  if (LocalName(element.Name()) == "region") {
    const auto id = Attribute(element, "id");
    const auto origin = PercentPair(Attribute(element, "origin"));
    const auto extent = PercentPair(Attribute(element, "extent"));
    if (!id.empty() && origin && extent && extent->first > 0 &&
        extent->second > 0) {
      const auto align = Attribute(element, "displayAlign");
      SubtitleLayout layout{.x = origin->first,
                            .y = origin->second,
                            .width = extent->first,
                            .height = extent->second};
      if (align == "after") {
        layout.y += layout.height;
        layout.vertical = SubtitleLayout::Anchor::kEnd;
      } else if (align == "center") {
        layout.y += layout.height / 2;
        layout.vertical = SubtitleLayout::Anchor::kMiddle;
      }
      regions.emplace(id, layout);
    }
  }
  for (const auto* child = element.FirstChildElement(); child;
       child = child->NextSiblingElement()) {
    ReadRegions(*child, regions);
  }
}

void AppendText(const XMLElement& element, std::string& output, bool& space) {
  for (const auto* node = element.FirstChild(); node;
       node = node->NextSibling()) {
    if (const auto* text = node->ToText()) {
      for (char c : std::string_view(text->Value())) {
        if (IsSpace(c)) {
          space = !output.empty() && output.back() != '\n';
        } else {
          if (space) {
            output += ' ';
          }
          output += c;
          space = false;
        }
      }
    } else if (const auto* child = node->ToElement()) {
      if (LocalName(child->Name()) == "br") {
        output += '\n';
        space = false;
      } else {
        AppendText(*child, output, space);
      }
    }
  }
}

struct Interval {
  int64_t start;
  int64_t end;
};

bool ReadCues(const XMLElement& element,
              Interval parent,
              Interval sample,
              std::string_view region,
              const Regions& regions,
              SubtitleTimeline& timeline) {
  const auto name = LocalName(element.Name());
  if (name != "body" && name != "div" && name != "p") {
    return false;
  }
  const auto begin = Attribute(element, "begin");
  const auto end = Attribute(element, "end");
  const auto duration = Attribute(element, "dur");
  const auto begin_offset =
      begin.empty() ? std::optional<int64_t>(0) : Time(begin);
  if (!begin_offset || *begin_offset > parent.end - parent.start) {
    return false;
  }
  const int64_t start = parent.start + *begin_offset;
  int64_t finish = parent.end;
  if (!end.empty()) {
    const auto offset = Time(end);
    if (!offset) {
      return false;
    }
    finish = parent.start + std::min(*offset, parent.end - parent.start);
  }
  if (!duration.empty()) {
    const auto length = Time(duration);
    if (!length || finish < start) {
      return false;
    }
    finish = start + std::min(*length, finish - start);
  }
  if (start >= finish || start >= sample.end || finish <= sample.start) {
    return false;
  }
  if (const auto local_region = Attribute(element, "region");
      !local_region.empty()) {
    region = local_region;
  }
  if (name == "p") {
    const auto it = regions.find(region);
    const auto layout =
        it == regions.end() ? std::nullopt : std::optional(it->second);
    bool space = false;
    std::string text;
    AppendText(element, text, space);
    return timeline.Add(std::max(start, sample.start),
                        std::min(finish, sample.end), text, layout);
  }

  bool added = false;
  for (const auto* child = element.FirstChildElement(); child;
       child = child->NextSiblingElement()) {
    added |= ReadCues(*child, {.start = start, .end = finish}, sample, region,
                      regions, timeline);
  }
  return added;
}
}  // namespace

bool AddTtml(SubtitleTimeline& timeline,
             std::string_view input,
             int64_t sample_start,
             int64_t sample_end) {
  if (input.empty() || input.size() > 8 * 1024 * 1024 || sample_start < 0 ||
      sample_end <= sample_start || input.find('\0') != input.npos ||
      input.find("<!DOCTYPE") != input.npos) {
    return false;
  }
  tinyxml2::XMLDocument document;
  if (document.Parse(input.data(), input.size()) != tinyxml2::XML_SUCCESS) {
    return false;
  }
  const auto* root = document.RootElement();
  if (!root || LocalName(root->Name()) != "tt") {
    return false;
  }
  Regions regions;
  const XMLElement* body = nullptr;
  for (const auto* child = root->FirstChildElement(); child;
       child = child->NextSiblingElement()) {
    const auto name = LocalName(child->Name());
    if (name == "head") {
      ReadRegions(*child, regions);
    } else if (name == "body") {
      body = child;
    }
  }
  return body && ReadCues(*body, {.start = 0, .end = sample_end},
                          {.start = sample_start, .end = sample_end}, {},
                          regions, timeline);
}
}  // namespace ave::media
