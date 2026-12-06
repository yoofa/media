/*
 * test_codec_helper.cc
 * Copyright (C) 2025 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "test_codec_helper.h"

#include "base/errors.h"
#include "base/logging.h"
#include "base/task_util/task_runner_factory.h"
#include "media/codec/codec_factory.h"
#include "media/foundation/media_errors.h"

namespace ave {
namespace media {
namespace test {

CodecPlatform NameToCodecPlatform(const std::string& name) {
  CodecPlatform platform = CodecPlatform::kDummy;
  if (name == "ffmpeg") {
    platform = kFFmpeg;
  } else if (name == "android_ndk") {
    platform = kAndroidNdkMediaCodec;
  } else if (name == "android_java") {
    platform = kAndroidJavaMediaCodec;
  }
  return platform;
}

TestCodecRunner::TestCodecRunner(CodecFactory* factory,
                                 base::TaskRunnerFactory* task_runner_factory,
                                 InputDataCallback input_cb,
                                 OutputDataCallback output_cb)
    : factory_(factory),
      input_cb_(std::move(input_cb)),
      output_cb_(std::move(output_cb)),
      is_encoder_(false),
      task_runner_(std::make_unique<base::TaskRunner>(
          task_runner_factory->CreateTaskRunner(
              "TestCodecRunner",
              base::TaskRunnerFactory::Priority::NORMAL))) {}

TestCodecRunner::~TestCodecRunner() {
  Stop();
}

status_t TestCodecRunner::Init(const std::string& mime,
                               bool is_encoder,
                               const std::shared_ptr<MediaMeta>& format) {
  is_encoder_ = is_encoder;
  format_ = format;

  auto config = std::make_shared<CodecConfig>();
  config->format = format;
  config->info.mime = mime;
  config->info.is_encoder = is_encoder;
  config->info.media_type = format ? format->stream_type() : MediaType::UNKNOWN;
  codec_ = factory_->CreateCodec(*config);
  if (!codec_) {
    AVE_LOG(LS_ERROR) << "Failed to create codec for mime: " << mime;
    return ERROR_UNSUPPORTED;
  }

  status_t err = codec_->Configure(config);
  if (err != OK) {
    AVE_LOG(LS_ERROR) << "Failed to configure codec: " << err;
    return err;
  }

  err = codec_->SetCallback(this);  // Set this as the callback
  if (err != OK) {
    AVE_LOG(LS_ERROR) << "Failed to set callback: " << err;
    return err;
  }

  return OK;
}

status_t TestCodecRunner::Start() {
  if (running_) {
    return INVALID_OPERATION;
  }

  status_t err = codec_->Start();
  if (err != OK) {
    AVE_LOG(LS_ERROR) << "Failed to start codec: " << err;
    return err;
  }

  running_ = true;
  error_ = false;
  eos_sent_ = false;

  return OK;
}

status_t TestCodecRunner::Stop() {
  if (!running_) {
    return OK;
  }

  running_ = false;
  if (codec_) {
    codec_->Stop();
    codec_->Release();
    codec_ = nullptr;
  }

  // Signal completion in case someone is waiting
  {
    std::scoped_lock lock(completion_lock_);
    completed_ = true;
    completion_cv_.notify_all();
  }

  return OK;
}

// CodecCallback implementation
void TestCodecRunner::OnInputBufferAvailable(size_t index) {
  AVE_LOG(LS_INFO) << "Input buffer available: " << index;
  if (!running_ || error_) {
    return;
  }

  task_runner_->PostTask([this, index]() { ProcessInput(index); });
}

void TestCodecRunner::OnOutputBufferAvailable(size_t index) {
  AVE_LOG(LS_INFO) << "Output buffer available: " << index;
  if (!running_ || error_) {
    return;
  }

  task_runner_->PostTask([this, index]() { ProcessOutput(index); });
}

void TestCodecRunner::OnOutputFormatChanged(
    const std::shared_ptr<MediaMeta>& /*format*/) {
  AVE_LOG(LS_INFO) << "Output format changed";
}

void TestCodecRunner::OnError(status_t error) {
  AVE_LOG(LS_ERROR) << "Codec error: " << error;
  task_runner_->PostTask([this, error]() { HandleError(error); });
}

void TestCodecRunner::OnFrameRendered(std::shared_ptr<Message> /*notify*/) {
  AVE_LOG(LS_INFO) << "Frame rendered";
}

void TestCodecRunner::ProcessInput(size_t /*index*/) {
  if (!running_ || error_ || eos_sent_) {
    return;
  }

  ssize_t buf_index = codec_->DequeueInputBuffer(0);
  if (buf_index < 0) {
    return;
  }

  std::shared_ptr<CodecBuffer> input_buffer;
  status_t err =
      codec_->GetInputBuffer(static_cast<size_t>(buf_index), input_buffer);
  if (err != OK || !input_buffer) {
    return;
  }

  const size_t kBufferSize = 4096;
  std::vector<uint8_t> buffer(kBufferSize);

  ssize_t bytes_read = input_cb_(buffer.data(), kBufferSize);
  if (bytes_read < 0) {
    HandleError(static_cast<status_t>(bytes_read));
    return;
  }

  {
    std::scoped_lock lock(completion_lock_);
    has_pending_input_ = true;
  }

  if (bytes_read == 0) {
    // End of stream
    input_buffer->SetRange(0, 0);
    codec_->QueueInputBuffer(static_cast<size_t>(buf_index));
    eos_sent_ = true;

    std::scoped_lock lock(completion_lock_);
    has_pending_input_ = false;
    CheckCompletion();
    return;
  }

  input_buffer->SetRange(0, bytes_read);
  memcpy(input_buffer->data(), buffer.data(), bytes_read);
  err = codec_->QueueInputBuffer(static_cast<size_t>(buf_index));
  if (err != OK) {
    AVE_LOG(LS_ERROR) << "Failed to queue input buffer: " << err;
    HandleError(err);
  }
}

void TestCodecRunner::ProcessOutput(size_t /*index*/) {
  if (!running_ || error_) {
    return;
  }

  ssize_t buf_index = codec_->DequeueOutputBuffer(0);
  if (buf_index < 0) {
    return;
  }

  std::shared_ptr<CodecBuffer> output_buffer;
  status_t err =
      codec_->GetOutputBuffer(static_cast<size_t>(buf_index), output_buffer);
  if (err != OK || !output_buffer) {
    return;
  }

  {
    std::scoped_lock lock(completion_lock_);
    has_pending_output_ = true;
  }

  ssize_t bytes_written =
      output_cb_(output_buffer->data(), output_buffer->size());
  if (bytes_written < 0) {
    HandleError(static_cast<status_t>(bytes_written));
    return;
  }

  err = codec_->ReleaseOutputBuffer(static_cast<size_t>(buf_index), false);
  if (err != OK) {
    HandleError(err);
  }

  {
    std::scoped_lock lock(completion_lock_);
    has_pending_output_ = false;
    CheckCompletion();
  }
}

void TestCodecRunner::CheckCompletion() {
  // Must be called with completion_lock_ held
  if (eos_sent_ && !has_pending_input_ && !has_pending_output_) {
    completed_ = true;
    completion_cv_.notify_all();
  }
}

status_t TestCodecRunner::WaitForCompletion() {
  std::unique_lock<std::mutex> lock(completion_lock_);
  completion_cv_.wait(lock, [this]() { return completed_ || error_; });
  return error_ ? static_cast<status_t>(ERROR_IO) : static_cast<status_t>(OK);
}

void TestCodecRunner::HandleError(status_t error) {
  AVE_LOG(LS_ERROR) << "TestCodecRunner error: " << error;
  error_ = true;
  Stop();
}

}  // namespace test
}  // namespace media
}  // namespace ave
