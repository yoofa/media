#include "subtitle.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <memory>

#include <libxml/parser.h>
#include <libxml/tree.h>

namespace ave::media {
namespace {
std::string_view XmlText(const xmlChar* text) {
  return text ? reinterpret_cast<const char*>(text) : "";
}

std::string Attribute(const xmlNode& element,
                      std::string_view local,
                      std::string_view namespace_uri = {}) {
  for (const auto* attr = element.properties; attr; attr = attr->next) {
    if (XmlText(attr->name) == local &&
        (namespace_uri.empty() ||
         (attr->ns && XmlText(attr->ns->href) == namespace_uri))) {
      const std::unique_ptr<xmlChar, xmlFreeFunc> value(
          xmlNodeListGetString(element.doc, attr->children, 1), xmlFree);
      return std::string(XmlText(value.get()));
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

struct Timing {
  uint32_t frame_rate;
  uint32_t sub_frame_rate;
  double effective_frame_rate;
  double tick_rate;
};

std::optional<Timing> ReadTiming(const xmlNode& root) {
  constexpr std::string_view kParameterNamespace =
      "http://www.w3.org/ns/ttml#parameter";
  const auto parameter = [&](std::string_view name) {
    return Attribute(root, name, kParameterNamespace);
  };
  const auto time_base = parameter("timeBase");
  if (!time_base.empty() && time_base != "media") {
    return {};
  }

  const auto frame_rate_text = parameter("frameRate");
  const auto sub_frame_rate_text = parameter("subFrameRate");
  const auto frame_rate = frame_rate_text.empty()
                              ? std::optional<uint32_t>(30)
                              : Number<uint32_t>(frame_rate_text);
  const auto sub_frame_rate = sub_frame_rate_text.empty()
                                  ? std::optional<uint32_t>(1)
                                  : Number<uint32_t>(sub_frame_rate_text);
  if (!frame_rate || *frame_rate == 0 || !sub_frame_rate ||
      *sub_frame_rate == 0) {
    return {};
  }

  double effective_frame_rate = *frame_rate;
  const auto multiplier = parameter("frameRateMultiplier");
  if (!multiplier.empty()) {
    const auto parts = Trim(multiplier);
    const auto split = parts.find_first_of(" \t\n\r");
    if (split == parts.npos) {
      return {};
    }
    const auto numerator = Number<uint32_t>(parts.substr(0, split));
    const auto denominator = Number<uint32_t>(Trim(parts.substr(split)));
    if (!numerator || *numerator == 0 || !denominator || *denominator == 0) {
      return {};
    }
    effective_frame_rate = effective_frame_rate * *numerator / *denominator;
  }

  const auto tick_rate_text = parameter("tickRate");
  double tick_rate =
      frame_rate_text.empty() ? 1 : effective_frame_rate * *sub_frame_rate;
  if (!tick_rate_text.empty()) {
    const auto explicit_tick_rate = Number<uint32_t>(tick_rate_text);
    if (!explicit_tick_rate || *explicit_tick_rate == 0) {
      return {};
    }
    tick_rate = *explicit_tick_rate;
  }
  return Timing{.frame_rate = *frame_rate,
                .sub_frame_rate = *sub_frame_rate,
                .effective_frame_rate = effective_frame_rate,
                .tick_rate = tick_rate};
}

std::optional<int64_t> Time(std::string_view text, const Timing& timing) {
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
    const auto seconds_and_frames = text.substr(minutes_end + 1);
    const auto frames_at = seconds_and_frames.find(':');
    const auto seconds_text = seconds_and_frames.substr(0, frames_at);
    const auto rest = Number<double>(seconds_text);
    if (!hours || !minutes || !rest || *hours < 0 || *minutes < 0 ||
        *minutes >= 60 || !std::isfinite(*rest) || *rest < 0 || *rest >= 60) {
      return {};
    }
    seconds = static_cast<double>(*hours) * 3600 + *minutes * 60 + *rest;

    if (frames_at != seconds_and_frames.npos) {
      if (seconds_text.find_first_not_of("0123456789") != seconds_text.npos) {
        return {};
      }
      const auto frame_text = seconds_and_frames.substr(frames_at + 1);
      const auto dot = frame_text.find('.');
      const auto frames = Number<uint32_t>(frame_text.substr(0, dot));
      const auto sub_frames =
          dot == frame_text.npos ? std::optional<uint32_t>(0)
                                 : Number<uint32_t>(frame_text.substr(dot + 1));
      if (!frames || *frames >= timing.frame_rate || !sub_frames ||
          *sub_frames >= timing.sub_frame_rate) {
        return {};
      }
      seconds +=
          (*frames + static_cast<double>(*sub_frames) / timing.sub_frame_rate) /
          timing.effective_frame_rate;
    }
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
    } else if (suffix == "f") {
      seconds = *value / timing.effective_frame_rate;
    } else if (suffix == "t") {
      seconds = *value / timing.tick_rate;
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

using Regions = std::map<std::string, SubtitleLayout, std::less<>>;

void ReadRegions(const xmlNode& element, Regions& regions) {
  if (XmlText(element.name) == "region") {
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
  for (const auto* child = element.children; child; child = child->next) {
    if (child->type == XML_ELEMENT_NODE) {
      ReadRegions(*child, regions);
    }
  }
}

using StyleNodes = std::map<std::string, const xmlNode*, std::less<>>;

void ReadStyleNodes(const xmlNode& element, StyleNodes& styles) {
  if (XmlText(element.name) == "style") {
    const auto id = Attribute(element, "id");
    if (!id.empty()) {
      styles.emplace(id, &element);
    }
  }
  for (const auto* node = element.children; node; node = node->next) {
    if (node->type == XML_ELEMENT_NODE) {
      ReadStyleNodes(*node, styles);
    }
  }
}

SubtitleTextSpan ApplyStyle(const xmlNode& element,
                            const StyleNodes& styles,
                            SubtitleTextSpan style,
                            int depth = 0) {
  const auto id = Attribute(element, "style");
  if (depth < 8) {
    if (const auto found = styles.find(id); found != styles.end()) {
      style = ApplyStyle(*found->second, styles, style, depth + 1);
    }
  }
  const auto weight = Attribute(element, "fontWeight");
  const auto slant = Attribute(element, "fontStyle");
  const auto decoration = Attribute(element, "textDecoration");
  if (weight == "bold") {
    style.flags |= kSubtitleBold;
  } else if (weight == "normal") {
    style.flags &= ~kSubtitleBold;
  }
  if (slant == "italic" || slant == "oblique") {
    style.flags |= kSubtitleItalic;
  } else if (slant == "normal") {
    style.flags &= ~kSubtitleItalic;
  }
  if (decoration == "underline") {
    style.flags |= kSubtitleUnderline;
  } else if (decoration == "noUnderline") {
    style.flags &= ~kSubtitleUnderline;
  }
  if (auto color = SubtitleColor(Attribute(element, "color"))) {
    style.foreground = color;
  }
  if (auto color = SubtitleColor(Attribute(element, "backgroundColor"))) {
    style.background = color;
  }
  return style;
}

void AppendText(const xmlNode& element,
                std::string& output,
                bool& space,
                const StyleNodes& styles,
                SubtitleTextSpan style,
                std::vector<SubtitleTextSpan>& spans) {
  for (const auto* node = element.children; node; node = node->next) {
    if (node->type == XML_TEXT_NODE || node->type == XML_CDATA_SECTION_NODE) {
      const auto offset = output.size();
      for (char c : XmlText(node->content)) {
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
      if (output.size() > offset && spans.size() < 256 &&
          (style.flags || style.foreground || style.background)) {
        style.start =
            SubtitleUtf16Length(std::string_view(output).substr(0, offset));
        style.end = style.start + SubtitleUtf16Length(
                                      std::string_view(output).substr(offset));
        spans.push_back(style);
      }
    } else if (node->type == XML_ELEMENT_NODE) {
      if (XmlText(node->name) == "br") {
        output += '\n';
        space = false;
      } else {
        AppendText(*node, output, space, styles,
                   ApplyStyle(*node, styles, style), spans);
      }
    }
  }
}

struct Interval {
  int64_t start;
  int64_t end;
};

struct SampleWindow {
  int64_t start;
  int64_t end;
  int64_t offset;
};

bool ReadCues(const xmlNode& element,
              Interval parent,
              SampleWindow sample,
              std::string_view region,
              const Regions& regions,
              const Timing& timing,
              SubtitleTimeline& timeline,
              const StyleNodes& styles,
              SubtitleTextSpan inherited) {
  const auto name = XmlText(element.name);
  if (name != "body" && name != "div" && name != "p") {
    return false;
  }
  const auto begin = Attribute(element, "begin");
  const auto end = Attribute(element, "end");
  const auto duration = Attribute(element, "dur");
  const auto begin_offset =
      begin.empty() ? std::optional<int64_t>(0) : Time(begin, timing);
  if (!begin_offset || *begin_offset > parent.end - parent.start) {
    return false;
  }
  const int64_t start = parent.start + *begin_offset;
  int64_t finish = parent.end;
  if (!end.empty()) {
    const auto offset = Time(end, timing);
    if (!offset) {
      return false;
    }
    finish = parent.start + std::min(*offset, parent.end - parent.start);
  }
  if (!duration.empty()) {
    const auto length = Time(duration, timing);
    if (!length || finish < start) {
      return false;
    }
    finish = start + std::min(*length, finish - start);
  }
  if (start >= finish || start >= sample.end || finish <= sample.start) {
    return false;
  }
  const auto local_region = Attribute(element, "region");
  if (!local_region.empty()) {
    region = local_region;
  }
  const auto style = ApplyStyle(element, styles, inherited);
  if (name == "p") {
    const auto it = regions.find(region);
    const auto layout =
        it == regions.end() ? std::nullopt : std::optional(it->second);
    bool space = false;
    std::string text;
    std::vector<SubtitleTextSpan> spans;
    AppendText(element, text, space, styles, style, spans);
    return timeline.Add(std::max(start, sample.start) + sample.offset,
                        std::min(finish, sample.end) + sample.offset, text,
                        layout, std::move(spans));
  }

  bool added = false;
  for (const auto* child = element.children; child; child = child->next) {
    if (child->type == XML_ELEMENT_NODE) {
      added |= ReadCues(*child, {.start = start, .end = finish}, sample, region,
                        regions, timing, timeline, styles, style);
    }
  }
  return added;
}
}  // namespace

bool AddTtml(SubtitleTimeline& timeline,
             std::string_view input,
             int64_t sample_start,
             int64_t sample_end,
             int64_t time_offset_us) {
  if (input.empty() || input.size() > 8 * 1024 * 1024 || sample_start < 0 ||
      sample_end <= sample_start || input.find('\0') != input.npos) {
    return false;
  }
  constexpr int kParseOptions = XML_PARSE_NONET | XML_PARSE_NO_XXE |
                                XML_PARSE_NOERROR | XML_PARSE_NOWARNING;
  const std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> document(
      xmlReadMemory(input.data(), static_cast<int>(input.size()), nullptr,
                    nullptr, kParseOptions),
      xmlFreeDoc);
  if (!document || document->intSubset || document->extSubset) {
    return false;
  }
  const auto* root = xmlDocGetRootElement(document.get());
  if (!root || XmlText(root->name) != "tt") {
    return false;
  }
  const auto timing = ReadTiming(*root);
  if (!timing) {
    return false;
  }
  Regions regions;
  StyleNodes styles;
  const xmlNode* body = nullptr;
  for (const auto* child = root->children; child; child = child->next) {
    if (child->type != XML_ELEMENT_NODE) {
      continue;
    }
    const auto name = XmlText(child->name);
    if (name == "head") {
      ReadRegions(*child, regions);
      ReadStyleNodes(*child, styles);
    } else if (name == "body") {
      body = child;
    }
  }
  if (!body ||
      (time_offset_us < 0 && sample_end > INT64_MAX + time_offset_us) ||
      time_offset_us >= sample_end) {
    return false;
  }
  const int64_t document_end = sample_end - time_offset_us;
  const int64_t document_start =
      std::max<int64_t>(0, sample_start - time_offset_us);
  return ReadCues(
      *body, {.start = 0, .end = document_end},
      {.start = document_start, .end = document_end, .offset = time_offset_us},
      {}, regions, *timing, timeline, styles, {});
}
}  // namespace ave::media
