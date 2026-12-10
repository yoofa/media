#ifndef MEDIA_SUBTITLE_SUBTITLE_H_
#define MEDIA_SUBTITLE_SUBTITLE_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace ave::media {

struct SubtitleBitmap {
  int width, height, stride;
  // RGBA8888 with straight alpha, row-major.
  std::vector<uint8_t> pixels;
};
struct SubtitleLayout {
  // Normalized top-left and extent in the displayed video rectangle.
  float x, y, width, height;
  enum class Space { kVideo, kViewport };
  enum class Anchor { kStart, kMiddle, kEnd };
  Space space = Space::kVideo;
  Anchor horizontal = Anchor::kStart, vertical = Anchor::kStart;
  int canvas_width = 0, canvas_height = 0;
  bool operator==(const SubtitleLayout&) const = default;
};
enum SubtitleTextFlag : uint8_t {
  kSubtitleBold = 1,
  kSubtitleItalic = 2,
  kSubtitleUnderline = 4,
};

struct SubtitleTextSpan {
  size_t start = 0, end = 0;  // UTF-16 code-unit offsets.
  uint8_t flags = 0;
  std::optional<uint32_t> foreground, background;  // ARGB.
  bool operator==(const SubtitleTextSpan&) const = default;
};

size_t SubtitleUtf16Length(std::string_view text);
std::optional<uint32_t> SubtitleColor(std::string_view value);

struct SubtitleCue {
  std::variant<std::string, SubtitleBitmap> content;
  std::optional<SubtitleLayout> layout;
  std::vector<SubtitleTextSpan> styles;
};
using SubtitleCues = std::vector<std::shared_ptr<const SubtitleCue>>;
struct SubtitleSnapshot {
  SubtitleCues cues;
  std::optional<int64_t> next_us;
};

class SubtitleTimeline {
 public:
  bool Add(int64_t start,
           int64_t end,
           std::string_view text,
           std::optional<SubtitleLayout> layout = {},
           std::vector<SubtitleTextSpan> styles = {});
  bool AddBitmap(int64_t start,
                 int64_t end,
                 SubtitleBitmap bitmap,
                 SubtitleLayout layout);
  void Replace(int64_t time, SubtitleCues cues);
  SubtitleSnapshot At(int64_t time) const;

 private:
  bool AddCue(int64_t start, int64_t end, SubtitleCue cue, size_t size);
  struct Event {
    SubtitleCues starts, ends;
    size_t active_intervals = 0;
    std::optional<SubtitleCues> replacement;
  };
  std::map<int64_t, Event> events_;
  // Sparse checkpoints bound replay after a random seek. Built on demand.
  mutable std::map<int64_t, SubtitleCues> checkpoints_;
  size_t bytes_ = 0;
  size_t count_ = 0;
};

std::shared_ptr<SubtitleTimeline> ParseSubRip(std::string_view input);
std::shared_ptr<SubtitleTimeline> ParseWebVtt(std::string_view input);
// An HLS WebVTT header can map its local time to the MPEG 90 kHz clock.
struct WebVttTimestampMap {
  int64_t local_us;
  int64_t transport_us;
};
std::optional<WebVttTimestampMap> ReadWebVttTimestampMap(
    std::string_view input);
bool AddWebVtt(SubtitleTimeline& timeline,
               std::string_view input,
               int64_t time_offset_us);
// Parses timed paragraphs and clips them to the enclosing media sample.
bool AddTtml(SubtitleTimeline& timeline,
             std::string_view input,
             int64_t sample_start = 0,
             int64_t sample_end = INT64_MAX,
             int64_t time_offset_us = 0);
bool AddTx3g(SubtitleTimeline& timeline,
             std::string_view sample,
             int64_t start,
             int64_t end);
bool AddSubtitleMarkup(SubtitleTimeline& timeline,
                       std::string_view payload,
                       int64_t start,
                       int64_t end,
                       std::optional<SubtitleLayout> layout,
                       bool webvtt);
std::string Tx3gText(std::string_view sample);
// The payload points into the input sample.
struct WebVttCue {
  std::string_view payload;
  std::optional<SubtitleLayout> layout;
};
std::vector<WebVttCue> Mp4WebVttCues(std::string_view sample);
std::string WebVttPlainText(std::string_view payload);
}  // namespace ave::media
#endif
