/*
 * ave_decode.cc
 * Copyright (C) 2024 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "base/errors.h"
#include "base/logging.h"
#include "base/units/time_delta.h"
#include "media/audio/channel_layout.h"
#include "media/codec/codec.h"
#include "media/codec/codec_factory.h"
#include "media/codec/codec_id.h"
#include "media/codec/default_codec_factory.h"
#include "media/codec/simple_passthrough_codec.h"
#include "media/foundation/aac/aac_utils.h"
#include "media/foundation/framing_queue.h"
#include "media/foundation/media_meta.h"

using ave::OK;
using ave::status_t;
using ave::media::ADTSHeader;
using ave::media::CHANNEL_LAYOUT_MONO;
using ave::media::CHANNEL_LAYOUT_STEREO;
using ave::media::Codec;
using ave::media::CodecBuffer;
using ave::media::CodecCallback;
using ave::media::CodecConfig;
using ave::media::CodecId;
using ave::media::CreateCodec;
using ave::media::DefaultCodecFactory;
using ave::media::FramingQueue;
using ave::media::GetChannelCount;
using ave::media::GetNextAACFrame;
using ave::media::GetSamplingRate;
using ave::media::MediaFrame;
using ave::media::MediaMeta;
using ave::media::MediaType;
using ave::media::Message;
using ave::media::ParseADTSHeader;
using ave::media::RegisterCodecFactory;
using ave::media::SimplePassthroughCodec;

class DecoderCallback : public CodecCallback {
 public:
  DecoderCallback() = default;

  void OnInputBufferAvailable(size_t index) override {
    AVE_LOG(LS_VERBOSE) << "Input buffer available: " << index;
    input_available_indices_.push_back(index);
  }

  void OnOutputBufferAvailable(size_t index) override {
    AVE_LOG(LS_VERBOSE) << "Output buffer available: " << index;
    output_available_indices_.push_back(index);
  }

  void OnOutputFormatChanged(
      const std::shared_ptr<MediaMeta>& /*format*/) override {
    AVE_LOG(LS_INFO) << "Output format changed";
  }

  void OnError(status_t error) override {
    AVE_LOG(LS_ERROR) << "Decoder error: " << error;
    has_error_ = true;
  }

  void OnFrameRendered(std::shared_ptr<Message> /*notify*/) override {
    AVE_LOG(LS_VERBOSE) << "Frame rendered";
  }

  std::vector<size_t> input_available_indices_;
  std::vector<size_t> output_available_indices_;
  bool has_error_ = false;
};

void PrintUsage(const char* program_name) {
  std::cout
      << "Usage: " << program_name
      << " --type <codec_type> [--passthrough] <input_file> <output_file> "
         "[options]\n";
  std::cout << "\nCodec types:\n";
  std::cout << "  Audio: aac, opus, mp3\n";
  std::cout << "  Video: h264, h265, vp8, vp9\n";
  std::cout << "\nOptions:\n";
  std::cout << "  --passthrough       Use SimplePassthroughCodec (no actual "
               "decoding)\n";
  std::cout << "  --width <w>         Video width (optional hint)\n";
  std::cout << "  --height <h>        Video height (optional hint)\n";
  std::cout << "  --sample_rate <sr>  Audio sample rate (optional hint)\n";
  std::cout << "  --channels <ch>     Audio channel count (optional hint)\n";
  std::cout << "  --force_s16         Force output to 16-bit PCM (convert if "
               "needed)\n";
  std::cout << "\nExamples:\n";
  std::cout << "  # Normal decoding (FFmpeg)\n";
  std::cout << "  " << program_name << " --type aac input.aac output.pcm\n";
  std::cout << "\n  # Passthrough mode (AAC frames passthrough, no decoding)\n";
  std::cout << "  " << program_name
            << " --type aac --passthrough input.aac output.aac\n";
  std::cout
      << "\n  # Passthrough mode (H264 frames passthrough, no decoding)\n";
  std::cout << "  " << program_name
            << " --type h264 --passthrough input.h264 output.h264\n";
  std::cout
      << "\nNote: In passthrough mode, frames are extracted but not decoded.\n";
  std::cout << "      The output will be the same format as input (frame by "
               "frame).\n";
}

CodecId GetCodecIdFromType(const std::string& type) {
  if (type == "aac") {
    return CodecId::AVE_CODEC_ID_AAC;
  }
  if (type == "opus") {
    return CodecId::AVE_CODEC_ID_OPUS;
  }
  if (type == "mp3") {
    return CodecId::AVE_CODEC_ID_MP3;
  }
  if (type == "h264" || type == "avc") {
    return CodecId::AVE_CODEC_ID_H264;
  }
  if (type == "h265" || type == "hevc") {
    return CodecId::AVE_CODEC_ID_HEVC;
  }
  if (type == "vp8") {
    return CodecId::AVE_CODEC_ID_VP8;
  }
  if (type == "vp9") {
    return CodecId::AVE_CODEC_ID_VP9;
  }
  return CodecId::AVE_CODEC_ID_NONE;
}

bool IsAudioCodec(CodecId codec_id) {
  return static_cast<uint32_t>(codec_id) >= 0x10000 &&
         static_cast<uint32_t>(codec_id) < 0x17000;
}

FramingQueue::CodecType GetFramingCodecType(const std::string& type) {
  if (type == "aac") {
    return FramingQueue::CodecType::kAAC;
  }

  if (type == "h264" || type == "avc") {
    return FramingQueue::CodecType::kH264;
  }
  // Default to H264 for other video codecs (might need adjustment)
  return FramingQueue::CodecType::kH264;
}

int main(int argc, char** argv) {
  if (argc < 3) {
    PrintUsage(argv[0]);
    return 1;
  }
  ave::base::LogMessage::LogToDebug(ave::base::LogSeverity::LS_VERBOSE);

  std::string codec_type;
  std::string input_file;
  std::string output_file;
  bool use_passthrough = false;
  bool force_s16 = false;

  int width = 0;
  int height = 0;
  int sample_rate = 0;
  int channels = 0;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--type" && i + 1 < argc) {
      codec_type = argv[++i];
    } else if (arg == "--simple") {
      // Kept for backward compatibility, but ignored
      continue;
    } else if (arg == "--passthrough") {
      use_passthrough = true;
    } else if (arg == "--force_s16") {
      force_s16 = true;
    } else if (arg == "--width" && i + 1 < argc) {
      width = std::stoi(argv[++i]);
    } else if (arg == "--height" && i + 1 < argc) {
      height = std::stoi(argv[++i]);
    } else if (arg == "--sample_rate" && i + 1 < argc) {
      sample_rate = std::stoi(argv[++i]);
    } else if (arg == "--channels" && i + 1 < argc) {
      channels = std::stoi(argv[++i]);
    } else if (input_file.empty()) {
      input_file = arg;
    } else if (output_file.empty()) {
      output_file = arg;
    }
  }

  if (input_file.empty() || output_file.empty()) {
    PrintUsage(argv[0]);
    return 1;
  }

  // For passthrough mode, codec type is still needed for framing
  if (use_passthrough && codec_type.empty()) {
    AVE_LOG(LS_ERROR)
        << "Codec type is required for --passthrough mode (for frame parsing)";
    PrintUsage(argv[0]);
    return 1;
  }

  // Create codec
  std::shared_ptr<Codec> codec;

  if (use_passthrough) {
    // Use passthrough codec (no actual decoding, but uses same data flow)
    AVE_LOG(LS_INFO) << "Using SimplePassthroughCodec with type " << codec_type
                     << ": " << input_file << " -> " << output_file;
    codec = std::make_shared<SimplePassthroughCodec>(false);
  } else {
    // Initialize codec factory (Default codec factory)
    auto default_factory = std::make_shared<DefaultCodecFactory>();
    RegisterCodecFactory(default_factory);

    if (codec_type.empty()) {
      AVE_LOG(LS_ERROR) << "Codec type is required";
      PrintUsage(argv[0]);
      return 1;
    }

    CodecId codec_id = GetCodecIdFromType(codec_type);
    if (codec_id == CodecId::AVE_CODEC_ID_NONE) {
      AVE_LOG(LS_ERROR) << "Unknown codec type: " << codec_type;
      return 1;
    }

    AVE_LOG(LS_INFO) << "Decoding " << input_file << " to " << output_file
                     << " using codec: " << codec_type;
  }

  // Open input and output files
  std::ifstream input(input_file, std::ios::binary);
  if (!input) {
    AVE_LOG(LS_ERROR) << "Failed to open input file: " << input_file;
    return 1;
  }

  std::ofstream output(output_file, std::ios::binary);
  if (!output) {
    AVE_LOG(LS_ERROR) << "Failed to open output file: " << output_file;
    return 1;
  }

  // Configure codec
  auto config = std::make_shared<CodecConfig>();

  auto format = std::make_shared<MediaMeta>();

  // Get codec ID for both passthrough and normal modes
  CodecId codec_id = GetCodecIdFromType(codec_type);
  bool is_audio = IsAudioCodec(codec_id);

  // Set codec ID (needed for framing queue type detection)
  format->SetCodec(codec_id);
  format->SetSampleRate(sample_rate);
  if (channels == 1) {
    format->SetChannelLayout(CHANNEL_LAYOUT_MONO);
  } else {
    format->SetChannelLayout(CHANNEL_LAYOUT_STEREO);
  }
  format->SetStreamType(is_audio ? MediaType::AUDIO : MediaType::VIDEO);

  if (!use_passthrough) {
    // For real codec, parse format parameters
    if (is_audio) {
      // For AAC with ADTS, we need to parse the first frame to get audio info
      if (codec_type == "aac") {
        // Read a small amount of data to parse ADTS header
        const size_t header_buffer_size = 1024;
        std::vector<uint8_t> header_buffer(header_buffer_size);
        input.read(reinterpret_cast<char*>(header_buffer.data()),
                   header_buffer_size);
        size_t bytes_read = input.gcount();

        if (bytes_read >= 7) {
          const uint8_t* data = header_buffer.data();
          size_t size = bytes_read;
          const uint8_t* frameStart = nullptr;
          size_t frameSize = 0;

          if (GetNextAACFrame(&data, &size, &frameStart, &frameSize) == OK) {
            ADTSHeader adts_header{};
            if (ParseADTSHeader(frameStart, frameSize, &adts_header) == OK) {
              uint32_t detected_sample_rate =
                  GetSamplingRate(adts_header.sampling_freq_index);
              uint8_t channel_count =
                  GetChannelCount(adts_header.channel_config);

              AVE_LOG(LS_INFO)
                  << "Detected AAC format: " << detected_sample_rate << "Hz, "
                  << channel_count << " channels";

              AVE_LOG(LS_INFO)
                  << "Detected AAC format: " << detected_sample_rate << "Hz, "
                  << channel_count << " channels";

              // Generate AudioSpecificConfig (ASC) from ADTS header
              // AOT (5 bits) | Freq (4 bits) | Chan (4 bits) | GASpecific (var)
              // For LC: AOT=2.
              // ADTS profile: 0=Main, 1=LC, 2=SSR. AOT = profile + 1.
              uint8_t aot = adts_header.profile + 1;
              uint8_t freq_idx = adts_header.sampling_freq_index;
              uint8_t chan_cfg = adts_header.channel_config;

              std::vector<uint8_t> asc;
              // Simple ASC for LC: 2 bytes
              // 5 bits AOT, 4 bits Freq, 4 bits Chan, 3 bits padding (0)
              uint16_t asc_config =
                  (aot << 11) | (freq_idx << 7) | (chan_cfg << 3);
              asc.push_back((asc_config >> 8) & 0xFF);
              asc.push_back(asc_config & 0xFF);

              // format->SetPrivateData(asc.size(), asc.data());
              // AVE_LOG(LS_INFO) << "Set AAC extradata: " << asc_config;

              // Don't set these for AAC decoder, let it detect from
              // stream/extradata to avoid conflicts
              // format->SetSampleRate(detected_sample_rate);
              // if (channel_count == 1) {
              //   format->SetChannelLayout(CHANNEL_LAYOUT_MONO);
              // } else if (channel_count == 2) {
              //   format->SetChannelLayout(CHANNEL_LAYOUT_STEREO);
              // } else {
              //   AVE_LOG(LS_WARNING)
              //       << "Unsupported channel count: " << channel_count;
              //   format->SetChannelLayout(CHANNEL_LAYOUT_STEREO);
              // }
            }
          }
        }

        // Reset file position to beginning
        input.clear();
        input.seekg(0, std::ios::beg);
      }
      // For decoders, don't set other parameters
      // Let the decoder detect them from the bitstream
    } else {
      format->SetStreamType(MediaType::VIDEO);
      // For decoders, don't set width/height etc.
      // Let the decoder detect them from the bitstream
    }
  }

  // Apply command line overrides/hints
  if (sample_rate > 0) {
    format->SetSampleRate(sample_rate);
  }

  if (channels > 0) {
    if (channels == 1) {
      format->SetChannelLayout(CHANNEL_LAYOUT_MONO);
    } else {
      format->SetChannelLayout(CHANNEL_LAYOUT_STEREO);
    }
  }

  if (width > 0) {
    format->SetWidth(width);
  }
  if (height > 0) {
    format->SetHeight(height);
  }

  // Default to 16-bit PCM output
  format->SetBitsPerSample(16);

  config->format = format;
  config->codec_id = codec_id;
  config->info.is_encoder = false;
  if (!use_passthrough) {
    codec = CreateCodec(*config);
    if (!codec) {
      AVE_LOG(LS_ERROR) << "Failed to create decoder for codec: " << codec_type;
      return 1;
    }
  }
  status_t result = codec->Configure(config);
  if (result != OK) {
    AVE_LOG(LS_ERROR) << "Failed to configure decoder: " << result;
    return 1;
  }

  // Set callback
  DecoderCallback callback;
  result = codec->SetCallback(&callback);
  if (result != OK) {
    AVE_LOG(LS_ERROR) << "Failed to set callback: " << result;
    return 1;
  }

  // Start codec
  result = codec->Start();
  if (result != OK) {
    AVE_LOG(LS_ERROR) << "Failed to start decoder: " << result;
    return 1;
  }

  AVE_LOG(LS_INFO) << "Decoder started successfully";

  // Create framing queue for parsing frames from raw bitstream
  FramingQueue::CodecType framing_type = GetFramingCodecType(codec_type);
  FramingQueue framing_queue(framing_type);

  // Main decode loop
  const size_t buffer_size = 65536;
  std::vector<uint8_t> read_buffer(buffer_size);
  bool input_eos = false;
  bool eos_sent = false;
  bool output_eos = false;
  int64_t frame_count = 0;
  int64_t output_frame_count = 0;
  uint64_t total_bytes_input = 0;
  uint64_t total_bytes_output = 0;

  AVE_LOG(LS_INFO) << "Starting decode loop";

  while (!output_eos) {
    // Step 1: Try to queue input buffer if we have data
    bool input_queued = false;

    // Feed more raw data into framing queue
    if (!input_eos && codec_id != CodecId::AVE_CODEC_ID_OPUS &&
        framing_queue.FrameCount() < 5) {
      input.read(reinterpret_cast<char*>(read_buffer.data()), buffer_size);
      size_t bytes_read = input.gcount();

      if (bytes_read > 0) {
        framing_queue.PushData(read_buffer.data(), bytes_read);
      }

      if (input.eof()) {
        input_eos = true;
        AVE_LOG(LS_INFO) << "Input end of stream reached";
        // Flush any partial access unit accumulated in the framing queue
        framing_queue.Flush();
      }
    }

    // Try to queue one input frame
    bool try_queue_input = false;
    if (codec_id == CodecId::AVE_CODEC_ID_OPUS) {
      try_queue_input = !input_eos;
    } else {
      try_queue_input = framing_queue.HasFrame();
    }

    if (try_queue_input && !eos_sent) {
      ssize_t input_index = codec->DequeueInputBuffer(10);
      if (input_index >= 0) {
        std::shared_ptr<CodecBuffer> input_buffer;
        result = codec->GetInputBuffer(input_index, input_buffer);
        if (result == OK && input_buffer) {
          bool frame_available = false;
          size_t frame_size = 0;
          const uint8_t* frame_data = nullptr;

          std::shared_ptr<MediaFrame> frame_ref;

          if (codec_id == CodecId::AVE_CODEC_ID_OPUS) {
            // Read next Opus frame directly from file
            uint32_t size = 0;
            if (input.read(reinterpret_cast<char*>(&size), sizeof(size))) {
              if (size > read_buffer.size()) {
                read_buffer.resize(size);
              }
              if (input.read(reinterpret_cast<char*>(read_buffer.data()),
                             size)) {
                frame_size = size;
                frame_data = read_buffer.data();
                frame_available = true;
              }
            } else {
              input_eos = true;
            }
          } else {
            frame_ref = framing_queue.PopFrame();
            if (frame_ref) {
              frame_size = frame_ref->size();
              frame_data = frame_ref->data();
              frame_available = true;
            }
          }

          if (frame_available) {
            input_buffer->EnsureCapacity(frame_size, true);
            std::memcpy(input_buffer->data(), frame_data, frame_size);
            input_buffer->SetRange(0, frame_size);

            auto meta = MediaMeta::CreatePtr();
            meta->SetDuration(
                ave::base::TimeDelta::Micros(frame_count * 1000000 / 30));
            input_buffer->format() = meta;

            result = codec->QueueInputBuffer(input_index);
            if (result == OK) {
              frame_count++;
              total_bytes_input += frame_size;
              input_queued = true;
            } else {
              AVE_LOG(LS_ERROR) << "Failed to queue input buffer: " << result;
            }
          }
        } else {
          AVE_LOG(LS_ERROR) << "Failed to get input buffer: " << result;
        }
      }
    } else if (input_eos &&
               (!framing_queue.HasFrame() ||
                codec_id == CodecId::AVE_CODEC_ID_OPUS) &&
               !eos_sent) {
      // Send EOS frame
      ssize_t input_index = codec->DequeueInputBuffer(10);
      if (input_index >= 0) {
        std::shared_ptr<CodecBuffer> input_buffer;
        result = codec->GetInputBuffer(input_index, input_buffer);
        if (result == OK && input_buffer) {
          input_buffer->SetRange(0, 0);
          input_buffer->format() = MediaMeta::CreatePtr();
          codec->QueueInputBuffer(input_index);
          AVE_LOG(LS_INFO) << "Sent EOS to decoder after " << frame_count
                           << " frames";
          eos_sent = true;
        }
      }
    }

    // Step 2: Try to dequeue output buffer
    // Use longer timeout if we just queued input, shorter if waiting for more
    // output
    int output_timeout = (input_queued || !eos_sent) ? 10 : 100;
    AVE_LOG(LS_VERBOSE) << "Trying to dequeue output, timeout: "
                        << output_timeout;
    ssize_t output_index = codec->DequeueOutputBuffer(output_timeout);
    AVE_LOG(LS_VERBOSE) << "DequeueOutputBuffer returned: " << output_index;

    if (output_index >= 0) {
      std::shared_ptr<CodecBuffer> output_buffer;
      result = codec->GetOutputBuffer(output_index, output_buffer);
      if (result == OK && output_buffer) {
        size_t size = output_buffer->size();

        if (size > 0) {
          // Check if conversion is needed
          if (force_s16 && output_buffer->format() &&
              output_buffer->format()->stream_type() == MediaType::AUDIO) {
            CodecId output_codec_id = output_buffer->format()->codec();

            if (output_codec_id == CodecId::AVE_CODEC_ID_PCM_F32LE) {
              // Convert Packed Float to Packed S16 in-place
              size_t sample_count = size / 4;
              auto* src = reinterpret_cast<float*>(output_buffer->data());
              auto* dst = reinterpret_cast<int16_t*>(output_buffer->data());

              for (size_t i = 0; i < sample_count; ++i) {
                float val = src[i];
                if (val > 1.0f) {
                  val = 1.0f;
                }
                if (val < -1.0f) {
                  val = -1.0f;
                }
                dst[i] = static_cast<int16_t>(val * 32767.0f);
              }
              size = sample_count * 2;
              output_buffer->SetRange(0, size);
            }
          }

          output.write(reinterpret_cast<const char*>(output_buffer->data()),
                       static_cast<std::streamsize>(size));
          if (output) {
            output_frame_count++;
            total_bytes_output += size;
            AVE_LOG(LS_VERBOSE) << "Output frame " << output_frame_count << ": "
                                << size << " bytes";
          }
        } else if (eos_sent) {
          // If we sent EOS and got empty buffer, consider it as EOS
          AVE_LOG(LS_INFO) << "Received empty buffer after EOS, decoding done";
          output_eos = true;
        }

        AVE_LOG(LS_VERBOSE) << "Released output buffer before " << output_index;
        codec->ReleaseOutputBuffer(output_index, false);
        AVE_LOG(LS_VERBOSE) << "Released output buffer " << output_index;
      }
    } else if (eos_sent) {
      // If we sent EOS and can't get more output, we're done
      AVE_LOG(LS_INFO) << "No more output after EOS";
      output_eos = true;
    }

    if (callback.has_error_) {
      AVE_LOG(LS_ERROR) << "Decoding error occurred";
      break;
    }
  }

  // Stop codec
  codec->Stop();
  codec->Release();

  input.close();
  output.close();

  AVE_LOG(LS_INFO) << "Decoding completed. Input frames: " << frame_count
                   << ", Output frames: " << output_frame_count
                   << ", Input bytes: " << total_bytes_input
                   << ", Output bytes: " << total_bytes_output;
  return 0;
}
