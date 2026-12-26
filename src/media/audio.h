#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "swf/sound_tags.h"

namespace reflash::audio {

/// Everything the mixer produces is 44.1 kHz float32 stereo, interleaved.
inline constexpr int kSampleRate = 44100;
inline constexpr int kChannels = 2;

/// A decoded sound: interleaved stereo float samples at kSampleRate.
struct Sound {
  std::vector<float> samples;

  std::size_t frames() const noexcept { return samples.size() / kChannels; }
  bool empty() const noexcept { return samples.empty(); }
  float durationSeconds() const noexcept {
    return static_cast<float>(frames()) / static_cast<float>(kSampleRate);
  }
};

struct DecodeResult {
  Sound sound;
  std::string error;

  bool ok() const noexcept { return error.empty(); }
};

/// Decodes a DefineSound payload (PCM, SWF ADPCM or MP3) to 44.1 kHz stereo.
DecodeResult decodeDefineSound(const swf::DefineSound& sound);

/// Decodes a movie's SoundStreamBlocks in order.
///
/// Decoding each block with a fresh MP3 decoder restarts it mid-stream: the
/// first frame it emits is silence (the bit reservoir has nothing to reference)
/// and the music that frame carries is lost, so a block decodes to a silent
/// head followed by a truncated tail. One decoder per stream keeps the reservoir
/// intact and yields the block's real samples, which is what makes streaming
/// audio continuous instead of stuttering every frame.
class StreamDecoder {
 public:
  explicit StreamDecoder(const swf::SoundStreamHead& head);
  ~StreamDecoder();
  StreamDecoder(const StreamDecoder&) = delete;
  StreamDecoder& operator=(const StreamDecoder&) = delete;

  /// Appends the samples `block` adds to `out`; false when the block is unusable.
  bool decode(std::span<const std::uint8_t> block, Sound& out);
  /// Drops decoder state so the next block starts a new stream.
  void reset();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

/// Decodes one SoundStreamBlock for the given stream head.
DecodeResult decodeStreamBlock(const swf::SoundStreamHead& head,
                               std::span<const std::uint8_t> block);

// --- building blocks (exposed for tests) -----------------------------------

/// SWF ADPCM: 2, 3, 4 or 5 bits per sample. Returns interleaved samples at the
/// stream's own rate; `consumed` receives the number of input bytes used.
std::vector<std::int16_t> decodeAdpcm(std::span<const std::uint8_t> data, int bits, int channels,
                                      std::size_t sample_count, std::size_t* consumed = nullptr);

/// PCM: 8-bit unsigned or 16-bit signed, mono or stereo, either byte order.
std::vector<std::int16_t> decodePcm(std::span<const std::uint8_t> data, int bits, int channels,
                                    bool big_endian, std::size_t sample_count);

/// Linear-interpolation resampler to 44.1 kHz, converting to float stereo.
std::vector<float> resampleTo44100(std::span<const std::int16_t> interleaved, int channels,
                                   int source_rate);

/// Decodes MPEG audio (ID3 and junk skipped) to 44.1 kHz stereo floats.
DecodeResult decodeMp3(std::span<const std::uint8_t> data, int seek_samples = 0);

/// Scales `samples` down when their peak exceeds full scale. MP3 reconstruction
/// overshoots 0 dBFS on loud transients (mpg123's float output keeps that), and
/// the mixer would hard-clip it; scaling the whole sound keeps the waveform.
void limitPeak(std::vector<float>& samples);

// --- mixer -----------------------------------------------------------------

/// One playing sound.
struct ChannelOptions {
  std::size_t begin_frame{0};  ///< first frame to play (inPoint)
  std::size_t end_frame{0};    ///< one past the last frame (0 = to the end)
  int loops{-1};               ///< 0 or 1 = play once, -1 = loop forever
  float volume{1.0f};          ///< 0..1
  float pan{0.0f};             ///< -1 (left) .. +1 (right)
  bool stream{false};          ///< frame-synced stream audio
};

/// Thread-safe multi-channel mixer.
///
/// The audio device callback pulls with mix(); scripts push with start()/stop().
class AudioMixer {
 public:
  using SoundPtr = std::shared_ptr<const Sound>;

  AudioMixer() = default;
  ~AudioMixer() = default;

  AudioMixer(const AudioMixer&) = delete;
  AudioMixer& operator=(const AudioMixer&) = delete;

  /// Decoded sound for a character, decoded once and cached by address.
  SoundPtr soundFor(const swf::DefineSound& definition);

  /// Registers an already decoded sound under a caller-chosen key.
  SoundPtr registerSound(const void* key, Sound sound);

  /// Starts a sound; returns a channel id that can be stopped or adjusted.
  std::uint64_t start(SoundPtr sound, ChannelOptions options = {});
  void stop(std::uint64_t channel);
  void stopAll();
  /// Stops every channel started from `sound`.
  void stopSound(const SoundPtr& sound);

  void setVolume(std::uint64_t channel, float volume);
  void setPan(std::uint64_t channel, float pan);
  float volume(std::uint64_t channel) const;
  float pan(std::uint64_t channel) const;

  /// Fills `out` with `frames` interleaved stereo samples and advances time.
  void mix(float* out, std::size_t frames);

  /// Stream audio: queued blocks play back-to-back, ignoring channel state.
  void queueStream(SoundPtr sound);
  void clearStream();
  std::size_t streamFramesQueued() const;

  /// Frames of streamed audio that must be buffered before the mixer starts
  /// playing it. Emscripten's audio callback only has one ScriptProcessorNode
  /// buffer (1024 frames) of slack, so a single slow movie frame starves the
  /// queue and the gap is audible as a click (Arabic: تقطيع). Holding ~93 ms
  /// absorbs that jitter.
  static constexpr std::size_t kStreamPreRollFrames = 4096;

  /// Times the stream queue ran dry after playback had started.
  std::size_t streamUnderruns() const;

  /// Channels that reached their end since the previous call.
  std::vector<std::uint64_t> takeFinished();
  /// Channels that were explicitly stopped since the previous call.
  std::vector<std::uint64_t> takeStopped();

  std::size_t activeChannels() const;
  /// Peak absolute sample of the last mix() call, for tests and level meters.
  float lastPeak() const;

 private:
  struct Channel {
    std::uint64_t id{0};
    SoundPtr sound;
    std::size_t position{0};
    std::size_t begin{0};
    std::size_t end{0};
    int loops{-1};
    float volume{1.0f};
    float pan{0.0f};
    bool stream{false};
  };

  mutable std::mutex mutex_;
  std::unordered_map<const void*, SoundPtr> cache_;
  std::vector<Channel> channels_;
  std::deque<float> stream_queue_;
  bool stream_started_{false};
  std::size_t stream_underruns_{0};
  std::uint64_t next_channel_id_{1};
  std::vector<std::uint64_t> finished_;
  std::vector<std::uint64_t> stopped_;
  float last_peak_{0.0f};
};

// --- WAV output -------------------------------------------------------------

/// Writes a streaming 16-bit PCM stereo WAV, patching the sizes on close.
class WavWriter {
 public:
  WavWriter() = default;
  ~WavWriter();

  WavWriter(const WavWriter&) = delete;
  WavWriter& operator=(const WavWriter&) = delete;

  bool open(const std::string& path, int sample_rate = kSampleRate);
  /// Appends interleaved float stereo samples, clipped to [-1, 1].
  bool append(const float* samples, std::size_t frames);
  bool close();
  bool isOpen() const noexcept { return file_ != nullptr; }
  std::size_t framesWritten() const noexcept { return frames_written_; }

 private:
  void* file_{nullptr};
  int sample_rate_{kSampleRate};
  std::size_t frames_written_{0};
};

}  // namespace reflash::audio
