#include <iostream>

extern "C" {
#include "third_party/ffmpeg/libavformat/avformat.h"
}

int main() {
  std::cout << "Demuxer (including aliases)\tDescription\n";
  void* cursor = nullptr;
  while (const AVInputFormat* format = av_demuxer_iterate(&cursor)) {
    std::cout << format->name << '\t'
              << (format->long_name ? format->long_name : "") << '\n';
  }
  return 0;
}
