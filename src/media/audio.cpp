#include "media/audio.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>

#if defined(REFLASH_HAVE_MPG123)
#include <mpg123.h>
#else
// Fallback for targets without libmpg123 (notably Emscripten): every sound in
// a Flash movie is usually MP3, so a player without a decoder is silent.
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#include "media/third_party/minimp3.h"
#endif

namespace reflash::audio {
namespace {

/// IMA-style step table shared by every SWF ADPCM bit depth.
constexpr int kStepTable[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,
    25,    28,    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,
    88,    97,    107,   118,   130,   143,   157,   173,   190,   209,   230,   253,   279,
    307,   337,   371,   408,   449,   494,   544,   598,   658,   724,   796,   876,   963,
    1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,  2272,  2499,  2749,  3024,  3327,
    3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487,
    12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

/// Step-index deltas indexed by the magnitude of the code.
constexpr int kIndex2[2] = {-1, 2};
constexpr int kIndex3[4] = {-1, -1, 2, 4};
constexpr int kIndex4[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
constexpr int kIndex5[16] = {-1, -1, -1, -1, -1, -1, -1, -1,
                             -1, -1, -1, -1, -1, -1, -1, -1};

int stepIndexDelta(int bits, int magnitude) {
  switch (bits) {
    case 2:
      return kIndex2[magnitude & 0x1];
    case 3:
      return kIndex3[magnitude & 0x3];
    case 4:
      return kIndex4[magnitude & 0x7];
    case 5:
      // 5-bit codes only raise the index for magnitudes 16..23.
      return magnitude >= 16 && magnitude < 24 ? kIndex5[magnitude - 16] : -1;
    default:
      return -1;
  }
}

/// MSB-first bit reader for ADPCM codes.
class BitCursor {
 public:
  explicit BitCursor(std::span<const std::uint8_t> data) : data_(data) {}

  bool read(int bits, int* value_out) {
    if (bit_ + static_cast<std::size_t>(bits) > data_.size() * 8) {
      return false;
    }
    int value = 0;
    for (int i = 0; i < bits; ++i) {
      const std::size_t bit = bit_ + static_cast<std::size_t>(i);
      const auto byte = data_[bit / 8];
      const int shift = 7 - static_cast<int>(bit % 8);
      value = (value << 1) | ((byte >> shift) & 1);
    }
    bit_ += static_cast<std::size_t>(bits);
    *value_out = value;
    return true;
  }

  std::size_t bitPosition() const noexcept { return bit_; }

 private:
  std::span<const std::uint8_t> data_;
  std::size_t bit_{0};
};

std::size_t bytesForBits(std::size_t bits) { return (bits + 7) / 8; }

int16_t clamp16(int value) {
  return static_cast<int16_t>(std::clamp(value, -32768, 32767));
}

/// Fade applied to each end of a mixed channel: 1.5 ms removes the step a
/// decoder leaves behind without smearing short UI clicks (which are ~10 ms).
constexpr std::size_t kDeclickFrames = 66;

/// Linear ramp in/out over `length` frames, scaled to 1.0 in the middle.
float declickGain(std::size_t offset, std::size_t length) {
  if (length <= 1) {
    return 1.0f;
  }
  const std::size_t fade = std::min(kDeclickFrames, length / 2);
  if (fade == 0) {
    return 1.0f;
  }
  if (offset < fade) {
    return static_cast<float>(offset) / static_cast<float>(fade);
  }
  const std::size_t remaining = length - offset;
  if (remaining <= fade) {
    return static_cast<float>(remaining) / static_cast<float>(fade);
  }
  return 1.0f;
}

}  // namespace

std::vector<std::int16_t> decodeAdpcm(std::span<const std::uint8_t> data, int bits, int channels,
                                      std::size_t sample_count, std::size_t* consumed) {
  std::vector<std::int16_t> out;
  if (bits < 2 || bits > 5 || channels < 1 || channels > 2) {
    if (consumed != nullptr) {
      *consumed = 0;
    }
    return out;
  }
  const std::size_t header = 2 * static_cast<std::size_t>(channels);
  if (data.size() < header) {
    if (consumed != nullptr) {
      *consumed = data.size();
    }
    return out;
  }

  int predictor[2] = {0, 0};
  int step_index[2] = {0, 0};
  for (int channel = 0; channel < channels; ++channel) {
    const auto low = static_cast<std::uint16_t>(data[channel * 2]);
    const auto high = static_cast<std::uint16_t>(data[channel * 2 + 1]);
    predictor[channel] = static_cast<std::int16_t>(low | (high << 8));
  }

  BitCursor cursor{data.subspan(header)};
  const std::size_t wanted = sample_count == 0 ? std::numeric_limits<std::size_t>::max()
                                               : sample_count;
  out.reserve(std::min<std::size_t>(wanted, 4096) * static_cast<std::size_t>(channels));
  const int magnitude_mask = (1 << (bits - 1)) - 1;

  std::size_t produced = 0;
  while (produced < wanted) {
    bool ran_out = false;
    for (int channel = 0; channel < channels; ++channel) {
      int code = 0;
      if (!cursor.read(bits, &code)) {
        ran_out = true;
        break;
      }
      const int sign = (code >> (bits - 1)) & 1;
      const int magnitude = code & magnitude_mask;
      const int step = kStepTable[step_index[channel]];
      int diff = ((2 * magnitude + 1) * step) >> bits;
      if (sign != 0) {
        diff = -diff;
      }
      predictor[channel] = clamp16(predictor[channel] + diff);
      step_index[channel] = std::clamp(step_index[channel] + stepIndexDelta(bits, magnitude), 0,
                                      88);
      out.push_back(static_cast<std::int16_t>(predictor[channel]));
    }
    if (ran_out) {
      break;
    }
    ++produced;
  }

  if (consumed != nullptr) {
    *consumed = header + bytesForBits(cursor.bitPosition());
  }
  return out;
}

std::vector<std::int16_t> decodePcm(std::span<const std::uint8_t> data, int bits, int channels,
                                    bool big_endian, std::size_t sample_count) {
  std::vector<std::int16_t> out;
  if (channels < 1 || channels > 2) {
    return out;
  }
  const std::size_t bytes_per_sample = static_cast<std::size_t>(bits) / 8;
  if (bytes_per_sample == 0) {
    return out;
  }
  const std::size_t frames_available = data.size() / (bytes_per_sample * static_cast<std::size_t>(channels));
  const std::size_t frames = sample_count == 0 ? frames_available
                                               : std::min(sample_count, frames_available);
  out.resize(frames * static_cast<std::size_t>(channels));

  std::size_t offset = 0;
  for (std::size_t frame = 0; frame < frames; ++frame) {
    for (int channel = 0; channel < channels; ++channel) {
      std::int16_t value = 0;
      if (bits == 8) {
        // 8-bit SWF PCM is unsigned.
        value = static_cast<std::int16_t>((static_cast<int>(data[offset]) - 128) * 256);
        offset += 1;
      } else {
        const auto low = static_cast<std::uint16_t>(data[offset]);
        const auto high = static_cast<std::uint16_t>(data[offset + 1]);
        const auto raw = big_endian ? static_cast<std::uint16_t>((low << 8) | high)
                                    : static_cast<std::uint16_t>(low | (high << 8));
        value = static_cast<std::int16_t>(raw);
        offset += 2;
      }
      out[frame * static_cast<std::size_t>(channels) + static_cast<std::size_t>(channel)] = value;
    }
  }
  return out;
}

std::vector<float> resampleTo44100(std::span<const std::int16_t> interleaved, int channels,
                                   int source_rate) {
  std::vector<float> out;
  if (channels < 1 || channels > 2 || source_rate <= 0) {
    return out;
  }
  const std::size_t in_frames = interleaved.size() / static_cast<std::size_t>(channels);
  if (in_frames == 0) {
    return out;
  }
  const auto sample_at = [&](std::size_t frame, int channel) -> float {
    return static_cast<float>(interleaved[frame * static_cast<std::size_t>(channels) +
                                         static_cast<std::size_t>(channel)]) /
           32768.0f;
  };

  if (source_rate == kSampleRate) {
    out.resize(in_frames * kChannels);
    for (std::size_t frame = 0; frame < in_frames; ++frame) {
      for (int channel = 0; channel < kChannels; ++channel) {
        // Mono is played on both sides.
        out[frame * kChannels + static_cast<std::size_t>(channel)] =
            sample_at(frame, channels == 1 ? 0 : channel);
      }
    }
    return out;
  }

  const double step = static_cast<double>(source_rate) / static_cast<double>(kSampleRate);
  const auto out_frames =
      static_cast<std::size_t>(static_cast<double>(in_frames) / step);
  out.resize(out_frames * kChannels);
  for (std::size_t frame = 0; frame < out_frames; ++frame) {
    const double position = static_cast<double>(frame) * step;
    const auto base = static_cast<std::size_t>(position);
    const double fraction = position - static_cast<double>(base);
    const std::size_t next = std::min(base + 1, in_frames - 1);
    for (int channel = 0; channel < kChannels; ++channel) {
      const int source_channel = channels == 1 ? 0 : channel;
      const float a = sample_at(base, source_channel);
      const float b = sample_at(next, source_channel);
      out[frame * kChannels + static_cast<std::size_t>(channel)] =
          static_cast<float>(a + (b - a) * fraction);
    }
  }
  return out;
}

void limitPeak(std::vector<float>& samples) {
  // Soft limiter: linear below the knee, tanh above it. Continuous in value and
  // slope at the knee so loud material rounds off instead of flat-topping.
  constexpr float knee = 0.7f;
  for (float& sample : samples) {
    const float magnitude = std::abs(sample);
    if (magnitude > knee) {
      const float over = (magnitude - knee) / (1.0f - knee);
      const float limited = knee + (1.0f - knee) * std::tanh(over);
      sample = std::copysign(limited, sample);
    }
  }
}

DecodeResult decodeMp3(std::span<const std::uint8_t> data, int seek_samples) {
  DecodeResult result;
#if defined(REFLASH_HAVE_MPG123)
  static std::once_flag init_once;
  std::call_once(init_once, [] {
    if (mpg123_init() != MPG123_OK) {
      // Decoding will fail later; nothing sensible to do here.
    }
  });

  int error = MPG123_OK;
  mpg123_handle* handle = mpg123_new(nullptr, &error);
  if (handle == nullptr) {
    result.error = "mpg123_new failed";
    return result;
  }
  mpg123_format_none(handle);
  // Ask for float stereo at the mixer's rate: mpg123 resamples for us.
  if (mpg123_format(handle, kSampleRate, MPG123_STEREO | MPG123_MONO, MPG123_ENC_FLOAT_32) !=
      MPG123_OK) {
    mpg123_delete(handle);
    result.error = "mpg123_format failed";
    return result;
  }
  if (mpg123_open_feed(handle) != MPG123_OK) {
    mpg123_delete(handle);
    result.error = "mpg123_open_feed failed";
    return result;
  }

  std::vector<float> decoded;
  std::vector<unsigned char> buffer(8192);
  if (mpg123_feed(handle, data.data(), data.size()) != MPG123_OK) {
    mpg123_delete(handle);
    result.error = "mpg123_feed failed";
    return result;
  }
  // Zero-length feed marks end of stream so buffered frames still decode.
  (void)mpg123_feed(handle, nullptr, 0);
  for (;;) {
    std::size_t done = 0;
    const int status = mpg123_read(handle, buffer.data(), buffer.size(), &done);
    if (done > 0) {
      const auto* samples = reinterpret_cast<const float*>(buffer.data());
      decoded.insert(decoded.end(), samples, samples + done / sizeof(float));
    }
    if (status == MPG123_DONE) {
      break;
    }
    if (status == MPG123_OK) {
      if (done == 0) {
        break;
      }
      continue;
    }
    if (status == MPG123_NEW_FORMAT) {
      continue;
    }
    // MPG123_NEED_MORE (all input consumed) and hard errors both end the loop.
    if (status != MPG123_NEED_MORE && decoded.empty()) {
      result.error = "MP3 decode failed";
    }
    break;
  }
  mpg123_delete(handle);

  if (decoded.empty()) {
    if (result.error.empty()) {
      result.error = "no MP3 frames";
    }
    return result;
  }

  // Output is stereo float; drop the samples the encoder padded.
  std::size_t skip = static_cast<std::size_t>(std::max(seek_samples, 0)) * kChannels;
  if (skip >= decoded.size()) {
    skip = 0;
  }
  decoded.erase(decoded.begin(), decoded.begin() + static_cast<std::ptrdiff_t>(skip));
  limitPeak(decoded);
  result.sound.samples = std::move(decoded);
  return result;
#else
  mp3dec_t decoder;
  mp3dec_init(&decoder);
  std::vector<std::int16_t> pcm;
  std::size_t offset = 0;
  int channels = 1;
  int rate = static_cast<int>(kSampleRate);
  while (offset < data.size()) {
    mp3d_sample_t frame[MINIMP3_MAX_SAMPLES_PER_FRAME];
    mp3dec_frame_info_t info{};
    const int samples = mp3dec_decode_frame(
        &decoder, data.data() + offset, static_cast<int>(data.size() - offset), frame, &info);
    if (info.frame_bytes <= 0) {
      break;
    }
    offset += static_cast<std::size_t>(info.frame_bytes);
    if (samples <= 0) {
      // Resynchronised over a tag or a corrupt frame; keep looking.
      continue;
    }
    channels = info.channels > 0 ? info.channels : 1;
    rate = info.hz > 0 ? info.hz : rate;
    pcm.insert(pcm.end(), frame, frame + static_cast<std::size_t>(samples) * channels);
  }
  if (pcm.empty()) {
    result.error = "no MP3 frames";
    return result;
  }
  result.sound.samples = resampleTo44100(pcm, channels, rate);
  limitPeak(result.sound.samples);
  if (result.sound.samples.empty()) {
    result.error = "MP3 resample produced nothing";
    return result;
  }
  const std::size_t skip =
      static_cast<std::size_t>(std::max(seek_samples, 0)) * kChannels;
  if (skip < result.sound.samples.size()) {
    result.sound.samples.erase(result.sound.samples.begin(),
                               result.sound.samples.begin() + static_cast<std::ptrdiff_t>(skip));
  }
  return result;
#endif
}

DecodeResult decodeDefineSound(const swf::DefineSound& sound) {
  DecodeResult result;
  const int channels = sound.channels();
  switch (sound.format) {
    case swf::SoundFormat::Mp3: {
      // DefineSound MP3 payloads start with the raw MPEG frames; tolerate a
      // stray two-byte prefix the way players do.
      auto data = std::span<const std::uint8_t>(sound.data);
      if (data.size() > 2 && !(data[0] == 0xFF && (data[1] & 0xE0) == 0xE0) &&
          data[2] == 0xFF && (data[3] & 0xE0) == 0xE0) {
        data = data.subspan(2);
      }
      return decodeMp3(data, 0);
    }
    case swf::SoundFormat::PcmBigEndian:
    case swf::SoundFormat::PcmLittleEndian: {
      const auto pcm = decodePcm(sound.data, sound.bitsPerSample(), channels,
                                 sound.format == swf::SoundFormat::PcmBigEndian,
                                 sound.sample_count);
      result.sound.samples =
          resampleTo44100(pcm, channels, static_cast<int>(sound.sample_rate));
      if (result.sound.empty()) {
        result.error = "empty PCM data";
      }
      return result;
    }
    case swf::SoundFormat::Adpcm: {
      const auto pcm = decodeAdpcm(sound.data, sound.bitsPerSample(), channels,
                                   sound.sample_count);
      result.sound.samples =
          resampleTo44100(pcm, channels, static_cast<int>(sound.sample_rate));
      if (result.sound.empty()) {
        result.error = "empty ADPCM data";
      }
      return result;
    }
    default:
      result.error = "unsupported sound format";
      return result;
  }
}

DecodeResult decodeStreamBlock(const swf::SoundStreamHead& head,
                               std::span<const std::uint8_t> block) {
  DecodeResult result;
  const int channels = head.is_stereo ? 2 : 1;
  switch (head.format) {
    case swf::SoundFormat::Mp3: {
      if (block.size() < 2) {
        result.error = "truncated MP3 stream block";
        return result;
      }
      const auto seek = static_cast<std::int16_t>(
          static_cast<std::uint16_t>(block[0]) | (static_cast<std::uint16_t>(block[1]) << 8));
      const int skip = std::max<int>(seek, 0) + std::max<int>(head.latency_seek, 0);
      return decodeMp3(block.subspan(2), skip);
    }
    case swf::SoundFormat::PcmBigEndian:
    case swf::SoundFormat::PcmLittleEndian: {
      const auto pcm = decodePcm(block, head.is_16_bit ? 16 : 8, channels,
                                 head.format == swf::SoundFormat::PcmBigEndian,
                                 head.sample_count);
      result.sound.samples =
          resampleTo44100(pcm, channels, static_cast<int>(head.sample_rate));
      return result;
    }
    case swf::SoundFormat::Adpcm: {
      const auto pcm = decodeAdpcm(block, head.is_16_bit ? 16 : 8, channels, head.sample_count);
      result.sound.samples =
          resampleTo44100(pcm, channels, static_cast<int>(head.sample_rate));
      return result;
    }
    default:
      result.error = "unsupported stream format";
      return result;
  }
}

namespace {

/// A SoundStreamBlock starts with two bytes that are not part of the bitstream
/// (the seek count, then zeros in the files real encoders write), so the MP3
/// data begins at the first sync word.
std::span<const std::uint8_t> streamMp3Payload(std::span<const std::uint8_t> block, int* seek) {
  *seek = 0;
  if (block.size() < 4) {
    return {};
  }
  const auto raw = static_cast<std::uint16_t>(block[0]) |
                   (static_cast<std::uint16_t>(block[1]) << 8);
  *seek = std::max(static_cast<int>(static_cast<std::int16_t>(raw)), 0);
  auto data = block.subspan(2);
  std::size_t skip = 0;
  while (skip + 1 < data.size() && !(data[skip] == 0xFF && (data[skip + 1] & 0xE0) == 0xE0)) {
    ++skip;
  }
  return data.subspan(skip);
}

}  // namespace

struct StreamDecoder::Impl {
  swf::SoundStreamHead head;
  bool first = true;
#if defined(REFLASH_HAVE_MPG123)
  mpg123_handle* handle = nullptr;
#else
  mp3dec_t decoder{};
  /// The stream bytes minimp3 has not consumed yet. Frames reference up to 511
  /// bytes of earlier data through the bit reservoir, so the buffer keeps a
  /// window of already-consumed bytes in front of the current frame.
  std::vector<std::uint8_t> pending;
  std::size_t offset = 0;
  int rate = kSampleRate;
#endif
};

StreamDecoder::StreamDecoder(const swf::SoundStreamHead& head) : impl_(std::make_unique<Impl>()) {
  impl_->head = head;
#if !defined(REFLASH_HAVE_MPG123)
  mp3dec_init(&impl_->decoder);
#endif
#if defined(REFLASH_HAVE_MPG123)
  if (head.format == swf::SoundFormat::Mp3) {
    static std::once_flag init_once;
    std::call_once(init_once, [] { (void)mpg123_init(); });
    int error = MPG123_OK;
    impl_->handle = mpg123_new(nullptr, &error);
    if (impl_->handle != nullptr) {
      mpg123_format_none(impl_->handle);
      (void)mpg123_format(impl_->handle, kSampleRate, MPG123_STEREO | MPG123_MONO,
                          MPG123_ENC_FLOAT_32);
      (void)mpg123_open_feed(impl_->handle);
    }
  }
#endif
}

StreamDecoder::~StreamDecoder() {
#if defined(REFLASH_HAVE_MPG123)
  if (impl_ != nullptr && impl_->handle != nullptr) {
    mpg123_delete(impl_->handle);
  }
#endif
}

void StreamDecoder::reset() {
  impl_->first = true;
#if defined(REFLASH_HAVE_MPG123)
  if (impl_->handle != nullptr) {
    (void)mpg123_close(impl_->handle);
    (void)mpg123_open_feed(impl_->handle);
  }
#else
  mp3dec_init(&impl_->decoder);
  impl_->pending.clear();
  impl_->offset = 0;
#endif
}

bool StreamDecoder::decode(std::span<const std::uint8_t> block, Sound& out) {
  if (impl_->head.format != swf::SoundFormat::Mp3) {
    // PCM and ADPCM blocks are self-contained, so a fresh decode is exact.
    auto decoded = decodeStreamBlock(impl_->head, block);
    if (!decoded.ok()) {
      return false;
    }
    out.samples.insert(out.samples.end(), decoded.sound.samples.begin(),
                       decoded.sound.samples.end());
    return true;
  }
  int seek = 0;
  const auto data = streamMp3Payload(block, &seek);
  if (data.empty()) {
    return false;
  }
  std::vector<float> decoded;
#if defined(REFLASH_HAVE_MPG123)
  if (impl_->handle == nullptr) {
    return false;
  }
  if (mpg123_feed(impl_->handle, data.data(), data.size()) != MPG123_OK) {
    return false;
  }
  std::vector<unsigned char> buffer(8192);
  for (;;) {
    std::size_t done = 0;
    const int status = mpg123_read(impl_->handle, buffer.data(), buffer.size(), &done);
    if (done > 0) {
      const auto* samples = reinterpret_cast<const float*>(buffer.data());
      decoded.insert(decoded.end(), samples, samples + done / sizeof(float));
    }
    if (status == MPG123_OK || status == MPG123_NEW_FORMAT) {
      if (done == 0) {
        break;
      }
      continue;
    }
    break;
  }
#else
  impl_->pending.insert(impl_->pending.end(), data.begin(), data.end());
  std::vector<std::int16_t> pcm;
  for (;;) {
    if (impl_->offset >= impl_->pending.size()) {
      break;
    }
    mp3d_sample_t frame[MINIMP3_MAX_SAMPLES_PER_FRAME];
    mp3dec_frame_info_t info{};
    const int samples = mp3dec_decode_frame(
        &impl_->decoder, impl_->pending.data() + impl_->offset,
        static_cast<int>(impl_->pending.size() - impl_->offset), frame, &info);
    if (info.frame_bytes <= 0) {
      break;  // the block ends mid-frame; the rest arrives with the next one
    }
    impl_->offset += static_cast<std::size_t>(info.frame_bytes);
    if (samples <= 0) {
      continue;
    }
    const int channels = info.channels > 0 ? info.channels : kChannels;
    if (info.hz > 0) {
      impl_->rate = info.hz;
    }
    pcm.insert(pcm.end(), frame, frame + static_cast<std::size_t>(samples) * channels);
  }
  // Drop the consumed window but keep the bytes the reservoir may still cite.
  constexpr std::size_t kReservoirWindow = 2048;
  if (impl_->offset > kReservoirWindow * 2) {
    const std::size_t keep_from = impl_->offset - kReservoirWindow;
    impl_->pending.erase(impl_->pending.begin(),
                         impl_->pending.begin() + static_cast<std::ptrdiff_t>(keep_from));
    impl_->offset -= keep_from;
  }
  if (!pcm.empty()) {
    decoded = resampleTo44100(pcm, kChannels, impl_->rate);
  }
#endif
  if (impl_->first) {
    // The block that starts a stream carries the decoder's start-up delay here,
    // which is at most one MPEG-1 Layer III frame. Anything larger is a stream
    // position: skipping that much would throw away real audio.
    constexpr int kMaxStartDelay = 1152;
    impl_->first = false;
    if (seek <= kMaxStartDelay) {
      const auto skip =
          std::min<std::size_t>(static_cast<std::size_t>(seek) * kChannels, decoded.size());
      decoded.erase(decoded.begin(), decoded.begin() + static_cast<std::ptrdiff_t>(skip));
    }
  }
  if (decoded.empty()) {
    return true;
  }
  limitPeak(decoded);
  out.samples.insert(out.samples.end(), decoded.begin(), decoded.end());
  return true;
}

// --- AudioMixer -------------------------------------------------------------

AudioMixer::SoundPtr AudioMixer::soundFor(const swf::DefineSound& definition) {
  {
    std::lock_guard<std::mutex> lock{mutex_};
    const auto found = cache_.find(&definition);
    if (found != cache_.end()) {
      return found->second;
    }
  }
  auto decoded = decodeDefineSound(definition);
  auto sound = std::make_shared<Sound>(std::move(decoded.sound));
  std::lock_guard<std::mutex> lock{mutex_};
  cache_[&definition] = sound;
  return sound;
}

AudioMixer::SoundPtr AudioMixer::registerSound(const void* key, Sound sound) {
  auto shared = std::make_shared<Sound>(std::move(sound));
  std::lock_guard<std::mutex> lock{mutex_};
  cache_[key] = shared;
  return shared;
}

std::uint64_t AudioMixer::start(SoundPtr sound, ChannelOptions options) {
  if (sound == nullptr || sound->empty()) {
    return 0;
  }
  std::lock_guard<std::mutex> lock{mutex_};
  Channel channel;
  channel.id = next_channel_id_++;
  channel.sound = std::move(sound);
  channel.begin = std::min(options.begin_frame, channel.sound->frames());
  channel.end = options.end_frame == 0 ? channel.sound->frames()
                                       : std::min(options.end_frame, channel.sound->frames());
  channel.position = channel.begin;
  channel.loops = options.loops;
  channel.volume = std::clamp(options.volume, 0.0f, 1.0f);
  channel.pan = std::clamp(options.pan, -1.0f, 1.0f);
  channel.stream = options.stream;
  if (channel.end <= channel.begin) {
    return 0;
  }
  channels_.push_back(std::move(channel));
  return channels_.back().id;
}

void AudioMixer::stop(std::uint64_t channel) {
  std::lock_guard<std::mutex> lock{mutex_};
  for (auto it = channels_.begin(); it != channels_.end(); ++it) {
    if (it->id == channel) {
      stopped_.push_back(channel);
      channels_.erase(it);
      return;
    }
  }
}

void AudioMixer::stopAll() {
  std::lock_guard<std::mutex> lock{mutex_};
  for (const auto& channel : channels_) {
    stopped_.push_back(channel.id);
  }
  channels_.clear();
  stream_queue_.clear();
}

void AudioMixer::stopSound(const SoundPtr& sound) {
  if (sound == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock{mutex_};
  for (auto it = channels_.begin(); it != channels_.end();) {
    if (it->sound == sound) {
      stopped_.push_back(it->id);
      it = channels_.erase(it);
    } else {
      ++it;
    }
  }
}

void AudioMixer::setVolume(std::uint64_t channel, float volume) {
  std::lock_guard<std::mutex> lock{mutex_};
  for (auto& entry : channels_) {
    if (entry.id == channel) {
      entry.volume = std::clamp(volume, 0.0f, 1.0f);
      return;
    }
  }
}

void AudioMixer::setPan(std::uint64_t channel, float pan) {
  std::lock_guard<std::mutex> lock{mutex_};
  for (auto& entry : channels_) {
    if (entry.id == channel) {
      entry.pan = std::clamp(pan, -1.0f, 1.0f);
      return;
    }
  }
}

float AudioMixer::volume(std::uint64_t channel) const {
  std::lock_guard<std::mutex> lock{mutex_};
  for (const auto& entry : channels_) {
    if (entry.id == channel) {
      return entry.volume;
    }
  }
  return 0.0f;
}

float AudioMixer::pan(std::uint64_t channel) const {
  std::lock_guard<std::mutex> lock{mutex_};
  for (const auto& entry : channels_) {
    if (entry.id == channel) {
      return entry.pan;
    }
  }
  return 0.0f;
}

namespace {

/// Soft limiter for the mixed bus: linear below the knee, tanh above it. The
/// curve is continuous in value and slope at the knee, so loud material rounds
/// off instead of acquiring the flat-topped harmonics of a hard clip.
float softLimit(float value) {
  constexpr float knee = 0.7f;
  const float magnitude = std::abs(value);
  if (magnitude <= knee) {
    return value;
  }
  const float over = (magnitude - knee) / (1.0f - knee);
  const float limited = knee + (1.0f - knee) * std::tanh(over);
  return std::copysign(limited, value);
}

}  // namespace

void AudioMixer::mix(float* out, std::size_t frames) {
  if (out == nullptr) {
    return;
  }
  std::fill(out, out + frames * kChannels, 0.0f);

  std::lock_guard<std::mutex> lock{mutex_};
  // Stream audio first: it is frame-synced, so it never loops or stops.
  // Streamed audio waits for the pre-roll cushion before it starts, and once it
  // has started it keeps draining even if the queue dips: stopping again would
  // add a second gap on top of the first.
  if (!stream_started_ && stream_queue_.size() >= kStreamPreRollFrames * kChannels) {
    stream_started_ = true;
  }
  if (stream_started_) {
    for (std::size_t i = 0; i < frames * kChannels && !stream_queue_.empty(); ++i) {
      out[i] += stream_queue_.front();
      stream_queue_.pop_front();
    }
    if (stream_queue_.empty()) {
      ++stream_underruns_;
      stream_started_ = false;
    }
  }

  for (auto it = channels_.begin(); it != channels_.end();) {
    Channel& channel = *it;
    if (channel.sound == nullptr) {
      it = channels_.erase(it);
      continue;
    }
    const auto& samples = channel.sound->samples;
    // Constant-power panning keeps the perceived loudness steady.
    const float angle = (channel.pan + 1.0f) * 0.25f * 3.14159265358979323846f;
    const float left_gain = std::cos(angle) * channel.volume;
    const float right_gain = std::sin(angle) * channel.volume;

    bool finished = false;
    for (std::size_t frame = 0; frame < frames; ++frame) {
      if (channel.position >= channel.end) {
        if (channel.loops < 0 || channel.loops > 1) {
          if (channel.loops > 1) {
            --channel.loops;
          }
          channel.position = channel.begin;
        } else {
          finished = true;
          break;
        }
      }
      // An MP3 rarely ends on a zero crossing, so starting or cutting a sound
      // at full gain steps the speaker and pops. Ramp the first and last
      // kDeclickFrames instead; the ramp also rides each loop seam.
      const float gain = declickGain(channel.position - channel.begin, channel.end - channel.begin);
      const std::size_t index = channel.position * kChannels;
      out[frame * kChannels] += samples[index] * left_gain * gain;
      out[frame * kChannels + 1] += samples[index + 1] * right_gain * gain;
      ++channel.position;
    }

    if (finished) {
      finished_.push_back(channel.id);
      it = channels_.erase(it);
    } else {
      ++it;
    }
  }

  float peak = 0.0f;
  for (std::size_t i = 0; i < frames * kChannels; ++i) {
    out[i] = softLimit(out[i]);
    peak = std::max(peak, std::abs(out[i]));
  }
  last_peak_ = peak;
}

void AudioMixer::queueStream(SoundPtr sound) {
  if (sound == nullptr || sound->empty()) {
    return;
  }
  std::lock_guard<std::mutex> lock{mutex_};
  stream_queue_.insert(stream_queue_.end(), sound->samples.begin(), sound->samples.end());
}

void AudioMixer::clearStream() {
  std::lock_guard<std::mutex> lock{mutex_};
  stream_queue_.clear();
  stream_started_ = false;
}

std::size_t AudioMixer::streamUnderruns() const {
  std::lock_guard<std::mutex> lock{mutex_};
  return stream_underruns_;
}

std::size_t AudioMixer::streamFramesQueued() const {
  std::lock_guard<std::mutex> lock{mutex_};
  return stream_queue_.size() / kChannels;
}

std::vector<std::uint64_t> AudioMixer::takeFinished() {
  std::lock_guard<std::mutex> lock{mutex_};
  std::vector<std::uint64_t> out;
  out.swap(finished_);
  return out;
}

std::vector<std::uint64_t> AudioMixer::takeStopped() {
  std::lock_guard<std::mutex> lock{mutex_};
  std::vector<std::uint64_t> out;
  out.swap(stopped_);
  return out;
}

std::size_t AudioMixer::activeChannels() const {
  std::lock_guard<std::mutex> lock{mutex_};
  return channels_.size();
}

float AudioMixer::lastPeak() const {
  std::lock_guard<std::mutex> lock{mutex_};
  return last_peak_;
}

// --- WavWriter --------------------------------------------------------------

namespace {

void putU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
}

void putU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
}

std::vector<std::uint8_t> wavHeader(int sample_rate, std::uint32_t data_bytes) {
  std::vector<std::uint8_t> header;
  header.insert(header.end(), {'R', 'I', 'F', 'F'});
  putU32(header, 36u + data_bytes);
  header.insert(header.end(), {'W', 'A', 'V', 'E'});
  header.insert(header.end(), {'f', 'm', 't', ' '});
  putU32(header, 16);
  putU16(header, 1);  // PCM
  putU16(header, kChannels);
  putU32(header, static_cast<std::uint32_t>(sample_rate));
  putU32(header, static_cast<std::uint32_t>(sample_rate * kChannels * 2));
  putU16(header, static_cast<std::uint16_t>(kChannels * 2));
  putU16(header, 16);
  header.insert(header.end(), {'d', 'a', 't', 'a'});
  putU32(header, data_bytes);
  return header;
}

}  // namespace

WavWriter::~WavWriter() { (void)close(); }

bool WavWriter::open(const std::string& path, int sample_rate) {
  if (file_ != nullptr) {
    (void)close();
  }
  sample_rate_ = sample_rate > 0 ? sample_rate : kSampleRate;
  auto* file = std::fopen(path.c_str(), "wb");
  if (file == nullptr) {
    return false;
  }
  file_ = file;
  frames_written_ = 0;
  const auto header = wavHeader(sample_rate_, 0);
  if (std::fwrite(header.data(), 1, header.size(), file) != header.size()) {
    (void)close();
    return false;
  }
  return true;
}

bool WavWriter::append(const float* samples, std::size_t frames) {
  if (file_ == nullptr || samples == nullptr || frames == 0) {
    return file_ != nullptr;
  }
  std::vector<std::int16_t> pcm(frames * kChannels);
  for (std::size_t i = 0; i < frames * kChannels; ++i) {
    const float clamped = std::clamp(samples[i], -1.0f, 1.0f);
    pcm[i] = static_cast<std::int16_t>(std::lround(clamped * 32767.0f));
  }
  auto* file = static_cast<std::FILE*>(file_);
  const auto bytes = pcm.size() * sizeof(std::int16_t);
  if (std::fwrite(pcm.data(), 1, bytes, file) != bytes) {
    return false;
  }
  frames_written_ += frames;
  return true;
}

bool WavWriter::close() {
  if (file_ == nullptr) {
    return true;
  }
  auto* file = static_cast<std::FILE*>(file_);
  const auto data_bytes = static_cast<std::uint32_t>(frames_written_ * kChannels * 2);
  const auto header = wavHeader(sample_rate_, data_bytes);
  bool ok = std::fseek(file, 0, SEEK_SET) == 0;
  ok = ok && std::fwrite(header.data(), 1, header.size(), file) == header.size();
  ok = (std::fclose(file) == 0) && ok;
  file_ = nullptr;
  return ok;
}

}  // namespace reflash::audio
