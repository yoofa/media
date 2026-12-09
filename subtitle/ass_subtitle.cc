#include "ass_subtitle.h"

#include <algorithm>
#include <array>
#include <cstdio>

#include <ass.h>

namespace ave::media {
namespace {

// libass supplies masks in drawing order with an inverted alpha channel.
SubtitleCues Composite(const ASS_Image* first, int width, int height) {
  int left = width, top = height, right = 0, bottom = 0;
  for (const auto* image = first; image; image = image->next) {
    left = std::min(left, image->dst_x);
    top = std::min(top, image->dst_y);
    right = std::max(right, image->dst_x + image->w);
    bottom = std::max(bottom, image->dst_y + image->h);
  }
  left = std::max(left, 0);
  top = std::max(top, 0);
  right = std::min(right, width);
  bottom = std::min(bottom, height);
  if (left >= right || top >= bottom) {
    return {};
  }

  SubtitleBitmap bitmap{.width = right - left,
                        .height = bottom - top,
                        .stride = (right - left) * 4,
                        .pixels = {}};
  bitmap.pixels.resize(static_cast<size_t>(bitmap.stride) * bitmap.height);
  for (const auto* image = first; image; image = image->next) {
    const std::array color{image->color >> 24, (image->color >> 16) & 255,
                           (image->color >> 8) & 255};
    const auto opacity = 255 - (image->color & 255);
    const int end_y = std::min(bottom, image->dst_y + image->h);
    const int end_x = std::min(right, image->dst_x + image->w);
    for (int y = std::max(top, image->dst_y); y < end_y; ++y) {
      const auto* mask =
          image->bitmap + static_cast<size_t>(y - image->dst_y) * image->stride;
      for (int x = std::max(left, image->dst_x); x < end_x; ++x) {
        const auto alpha = (mask[x - image->dst_x] * opacity + 127) / 255;
        const auto inverse = 255 - alpha;
        auto* pixel = bitmap.pixels.data() +
                      static_cast<size_t>(y - top) * bitmap.stride +
                      (x - left) * 4;
        for (size_t channel = 0; channel < color.size(); ++channel) {
          pixel[channel] = static_cast<uint8_t>(
              (color[channel] * alpha + pixel[channel] * inverse + 127) / 255);
        }
        pixel[3] =
            static_cast<uint8_t>(alpha + (pixel[3] * inverse + 127) / 255);
      }
    }
  }
  for (size_t i = 0; i < bitmap.pixels.size(); i += 4) {
    const auto alpha = bitmap.pixels[i + 3];
    if (alpha != 0 && alpha != 255) {
      for (size_t channel = 0; channel < 3; ++channel) {
        bitmap.pixels[i + channel] = static_cast<uint8_t>(std::min(
            255, (bitmap.pixels[i + channel] * 255 + alpha / 2) / alpha));
      }
    }
  }
  const SubtitleLayout layout{
      .x = static_cast<float>(left) / static_cast<float>(width),
      .y = static_cast<float>(top) / static_cast<float>(height),
      .width = static_cast<float>(bitmap.width) / static_cast<float>(width),
      .height = static_cast<float>(bitmap.height) / static_cast<float>(height),
      .canvas_width = width,
      .canvas_height = height};
  return {std::make_shared<SubtitleCue>(
      SubtitleCue{.content = std::move(bitmap), .layout = layout})};
}

const char* DefaultFont() {
#if defined(AVE_ANDROID)
  constexpr auto paths = std::to_array({
      "/system/fonts/Roboto-Regular.ttf",
      "/system/fonts/Roboto-Regular.otf",
      "/system/fonts/RobotoStatic-Regular.ttf",
      "/system/fonts/NotoSansCJK-Regular.ttc",
  });
#else
  constexpr auto paths = std::to_array({
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
      "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
  });
#endif
  for (const char* path : paths) {
    if (std::FILE* file = std::fopen(path, "rb")) {
      std::fclose(file);
      return path;
    }
  }
  return nullptr;
}

}  // namespace

struct AssSubtitle::State {
  std::unique_ptr<ASS_Library, decltype(&ass_library_done)> library{
      ass_library_init(), ass_library_done};
  std::unique_ptr<ASS_Renderer, decltype(&ass_renderer_done)> renderer{
      nullptr, ass_renderer_done};
  std::unique_ptr<ASS_Track, decltype(&ass_free_track)> track{nullptr,
                                                              ass_free_track};
  SubtitleCues cues;
  int width = 0;
  int height = 0;

  bool Init() {
    if (!library) {
      return false;
    }
    ass_set_message_cb(
        library.get(), [](int, const char*, va_list, void*) {}, nullptr);
    ass_set_extract_fonts(library.get(), 1);
    renderer.reset(ass_renderer_init(library.get()));
    return renderer != nullptr;
  }
};

AssSubtitle::AssSubtitle(std::unique_ptr<State> state)
    : state_(std::move(state)) {}

AssSubtitle::~AssSubtitle() = default;

std::shared_ptr<AssSubtitle> AssSubtitle::Open(std::string script) {
  auto state = std::make_unique<State>();
  if (script.empty() || script.size() > 8 * 1024 * 1024 || !state->Init()) {
    return {};
  }
  state->track.reset(ass_read_memory(state->library.get(), script.data(),
                                     script.size(), nullptr));
  if (!state->track || state->track->n_events == 0) {
    return {};
  }
  ass_set_fonts(state->renderer.get(), DefaultFont(), nullptr,
                ASS_FONTPROVIDER_NONE, nullptr, 1);
  return std::shared_ptr<AssSubtitle>(new AssSubtitle(std::move(state)));
}

std::shared_ptr<AssSubtitle> AssSubtitle::OpenEmbedded(
    std::span<const uint8_t> header,
    std::span<const SubtitleFont> fonts) {
  auto state = std::make_unique<State>();
  if (header.empty() || header.size() > 8 * 1024 * 1024 || !state->Init()) {
    return {};
  }
  for (const auto& font : fonts) {
    if (font.data && font.data->size() <= 32 * 1024 * 1024) {
      ass_add_font(state->library.get(), font.name.c_str(),
                   font.data->data<char>(),
                   static_cast<int>(font.data->size()));
    }
  }
  state->track.reset(ass_new_track(state->library.get()));
  if (!state->track) {
    return {};
  }
  ass_process_codec_private(state->track.get(),
                            reinterpret_cast<const char*>(header.data()),
                            static_cast<int>(header.size()));
  ass_set_fonts(state->renderer.get(), DefaultFont(), nullptr,
                ASS_FONTPROVIDER_NONE, nullptr, 1);
  return std::shared_ptr<AssSubtitle>(new AssSubtitle(std::move(state)));
}

bool AssSubtitle::AddPacket(std::string_view packet,
                            int64_t start_us,
                            int64_t duration_us) {
  if (packet.empty() || packet.size() > 65536 || start_us < 0 ||
      duration_us <= 0 || state_->track->n_events >= 100000) {
    return false;
  }
  const int count = state_->track->n_events;
  ass_process_chunk(state_->track.get(), packet.data(),
                    static_cast<int>(packet.size()), start_us / 1000,
                    std::max<int64_t>(1, duration_us / 1000));
  return state_->track->n_events != count;
}

SubtitleSnapshot AssSubtitle::At(int64_t time_us, int width, int height) {
  const int64_t time_ms = time_us / 1000;
  const bool resized = state_->width != width || state_->height != height;
  if (resized) {
    state_->width = width;
    state_->height = height;
    ass_set_frame_size(state_->renderer.get(), width, height);
    ass_set_storage_size(state_->renderer.get(), width, height);
  }
  SubtitleSnapshot snapshot;
  bool active = false;
  const auto events = std::span(state_->track->events,
                                static_cast<size_t>(state_->track->n_events));
  for (const auto& event : events) {
    if (event.Start > time_ms) {
      const int64_t next_us = event.Start * 1000;
      if (!snapshot.next_us || next_us < *snapshot.next_us) {
        snapshot.next_us = next_us;
      }
    } else if (time_ms < event.Start + event.Duration) {
      active = true;
    }
  }
  int changed = 0;
  const auto* images = ass_render_frame(state_->renderer.get(),
                                        state_->track.get(), time_ms, &changed);
  if (resized || changed != 0) {
    state_->cues = Composite(images, width, height);
  }
  snapshot.cues = state_->cues;
  if (active) {
    const auto next_frame = time_us + 33333;
    snapshot.next_us =
        std::min(snapshot.next_us.value_or(next_frame), next_frame);
  }
  return snapshot;
}

}  // namespace ave::media
