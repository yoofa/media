#include "pgs.h"
#include <algorithm>
#include <cstring>
#include <utility>
#include "base/byte_utils.h"
extern "C" {
#include "libavcodec/avcodec.h"
}
namespace ave::media {
std::shared_ptr<PgsSource> PgsSource::Open(std::string bytes) {
  if (bytes.size() > 64 * 1024 * 1024 ||
      !avcodec_find_decoder(AV_CODEC_ID_HDMV_PGS_SUBTITLE)) {
    return {};
  }
  auto result = std::make_shared<PgsSource>();
  size_t epoch = 0;
  int64_t start = -1;
  size_t epoch_rle_bytes = 0;
  for (size_t at = 0; at < bytes.size();) {
    if (bytes.size() - at < 13) {
      return {};
    }
    const auto* p = reinterpret_cast<const uint8_t*>(bytes.data() + at);
    if (p[0] != 'P' || p[1] != 'G') {
      return {};
    }
    size_t len = base::U16_AT(p + 11);
    if (len > bytes.size() - at - 13) {
      return {};
    }
    if (p[10] == 0x16) {
      if (len < 11 || start >= 0) {
        return {};
      }
      const auto w = base::U16_AT(p + 13), h = base::U16_AT(p + 15);
      if (!w || !h || uint64_t{w} * h > 8192ULL * 2160) {
        return {};
      }
      if (p[20] >> 6) {
        epoch = at;
        epoch_rle_bytes = 0;
      }
      if (p[23] > 2 || len < 11 + 8U * p[23]) {
        return {};
      }
      for (size_t i = 0; i < p[23]; ++i) {
        // The bundled decoder does not apply source-object cropping.
        if ((p[27 + i * 8] & 0x80) != 0) {
          return {};
        }
      }
      start = static_cast<int64_t>(base::U32_AT(p + 2)) * 100 / 9;
    }
    if (p[10] == 0x15) {
      if (len < 5) {
        return {};
      }
      if (p[16] & 0x80) {
        if (len < 11) {
          return {};
        }
        const uint32_t declared =
            (uint32_t{p[17]} << 16) | base::U16_AT(p + 18);
        const uint32_t w = base::U16_AT(p + 20), h = base::U16_AT(p + 22);
        if (declared < 4 || declared > 8 * 1024 * 1024 || w == 0 || h == 0 ||
            uint64_t{w} * h > 8 * 1024 * 1024) {
          return {};
        }
        epoch_rle_bytes += declared;
        if (epoch_rle_bytes > 32 * 1024 * 1024) {
          return {};
        }
      }
    }
    if (p[10] == 0x14 && (len < 2 || (len - 2) % 5 != 0)) {
      return {};
    }
    at += 13 + len;
    if (p[10] == 0x80) {
      if (len != 0 || start < 0 || result->displays_.size() >= 100000 ||
          (!result->displays_.empty() &&
           start < result->displays_.back().time)) {
        return {};
      }
      result->displays_.push_back({.time = start, .epoch = epoch, .end = at});
      start = -1;
    }
  }
  if (start >= 0 || result->displays_.empty()) {
    return {};
  }
  result->bytes_ = std::move(bytes);
  return result;
}
int PgsSource::DisplayAt(int64_t time) const {
  return static_cast<int>(
             std::ranges::upper_bound(displays_, time, {}, &Display::time) -
             displays_.begin()) -
         1;
}
std::optional<int64_t> PgsSource::Next(int display) const {
  const auto next = static_cast<size_t>(static_cast<int64_t>(display) + 1);
  if (next < displays_.size()) {
    return displays_[next].time;
  }
  return {};
}
std::optional<SubtitleCues> PgsSource::Decode(int display) const {
  if (display < 0) {
    return SubtitleCues{};
  }
  if (static_cast<size_t>(display) >= displays_.size()) {
    return {};
  }
  const auto* codec = avcodec_find_decoder(AV_CODEC_ID_HDMV_PGS_SUBTITLE);
  const auto free_context = [](AVCodecContext* p) { avcodec_free_context(&p); };
  std::unique_ptr<AVCodecContext, decltype(free_context)> context(
      avcodec_alloc_context3(codec), free_context);
  if (!context) {
    return {};
  }
  context->err_recognition = AV_EF_EXPLODE;
  context->max_pixels = 8192LL * 2160;
  context->pkt_timebase = {.num = 1, .den = 90000};
  if (avcodec_open2(context.get(), codec, nullptr) < 0) {
    return {};
  }
  const auto free_packet = [](AVPacket* p) { av_packet_free(&p); };
  std::unique_ptr<AVPacket, decltype(free_packet)> packet(av_packet_alloc(),
                                                          free_packet);
  if (!packet) {
    return {};
  }
  const auto& set = displays_[display];
  for (size_t at = set.epoch; at < set.end;) {
    const auto* p = reinterpret_cast<const uint8_t*>(bytes_.data() + at);
    int n = base::U16_AT(p + 11) + 3;
    if (av_new_packet(packet.get(), n) < 0) {
      return {};
    }
    std::memcpy(packet->data, p + 10, n);
    packet->pts = base::U32_AT(p + 2);
    at += 10 + n;
    AVSubtitle sub{};
    int got = 0;
    auto status =
        avcodec_decode_subtitle2(context.get(), &sub, &got, packet.get());
    av_packet_unref(packet.get());
    std::unique_ptr<AVSubtitle, decltype(&avsubtitle_free)> cleanup(
        &sub, avsubtitle_free);
    if (status < 0) {
      return {};
    }
    if (!got || at != set.end) {
      continue;
    }
    SubtitleCues cues;
    size_t pixels = 0;
    for (unsigned i = 0; i < sub.num_rects; i++) {
      const auto& r = *sub.rects[i];
      if (r.type != SUBTITLE_BITMAP || r.w <= 0 || r.h <= 0 || r.w > 8192 ||
          r.h > 4320 || r.linesize[0] < r.w || !r.data[0] || !r.data[1] ||
          r.nb_colors <= 0 || context->width <= 0 || context->height <= 0) {
        return {};
      }
      pixels += static_cast<size_t>(r.w) * r.h;
      if (pixels > 8 * 1024 * 1024) {
        return {};
      }
      SubtitleBitmap bitmap{
          .width = r.w, .height = r.h, .stride = r.w * 4, .pixels = {}};
      bitmap.pixels.reserve(static_cast<size_t>(bitmap.stride) * r.h);
      for (int y = 0; y < r.h; ++y) {
        for (int x = 0; x < r.w; ++x) {
          auto index = r.data[0][y * r.linesize[0] + x];
          if (std::cmp_greater_equal(index, r.nb_colors)) {
            return {};
          }
          uint32_t argb = 0;
          std::memcpy(&argb, r.data[1] + index * 4, 4);
          for (unsigned shift : {16U, 8U, 0U, 24U}) {
            bitmap.pixels.push_back(static_cast<uint8_t>(argb >> shift));
          }
        }
      }
      const auto w = static_cast<float>(context->width),
                 h = static_cast<float>(context->height);
      cues.push_back(std::make_shared<SubtitleCue>(SubtitleCue{
          .content = std::move(bitmap),
          .layout = SubtitleLayout{.x = static_cast<float>(r.x) / w,
                                   .y = static_cast<float>(r.y) / h,
                                   .width = static_cast<float>(r.w) / w,
                                   .height = static_cast<float>(r.h) / h,
                                   .canvas_width = context->width,
                                   .canvas_height = context->height}}));
    }
    return cues;
  }
  return {};
}
}  // namespace ave::media
