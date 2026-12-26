#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "avm/avm1/action.h"
#include "avm/avm1/clip.h"
#include "media/audio.h"
#include "render/displaylist.h"
#include "support/swf_builder.h"
#include "swf/reader.h"
#include "swf/sound_tags.h"

namespace {

int g_failures = 0;

void check(bool passed, const char* expression, int line) {
  if (!passed) {
    std::fprintf(stderr, "  FAIL (line %d): %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using reflash::Atom;
using reflash::MovieDefinition;
using reflash::Stage;
using reflash::avm1::Runtime;
using namespace reflash::test;

namespace audio = reflash::audio;

// --- helpers ---------------------------------------------------------------

/// Peak absolute sample of an interleaved buffer.
float peakOf(std::span<const float> samples) {
  float peak = 0.0f;
  for (const float value : samples) {
    peak = std::max(peak, std::fabs(value));
  }
  return peak;
}

/// One cycle-per-`period` square-ish wave as 16-bit samples (audible, loud).
std::vector<std::int16_t> tone(int samples, int period = 32) {
  std::vector<std::int16_t> out(static_cast<std::size_t>(samples));
  for (int i = 0; i < samples; ++i) {
    out[static_cast<std::size_t>(i)] = (i / (period / 2)) % 2 == 0 ? 24000 : -24000;
  }
  return out;
}

std::vector<std::uint8_t> bytesOf(const std::vector<std::int16_t>& samples, bool big_endian) {
  std::vector<std::uint8_t> out;
  out.reserve(samples.size() * 2);
  for (const auto sample : samples) {
    const auto bits = static_cast<std::uint16_t>(sample);
    if (big_endian) {
      out.push_back(static_cast<std::uint8_t>(bits >> 8));
      out.push_back(static_cast<std::uint8_t>(bits & 0xFFu));
    } else {
      out.push_back(static_cast<std::uint8_t>(bits & 0xFFu));
      out.push_back(static_cast<std::uint8_t>(bits >> 8));
    }
  }
  return out;
}

/// Parses `bytes` into a movie definition and a stage that outlive the fixture.
struct Fixture {
  std::optional<swf::Reader> reader;
  std::optional<MovieDefinition> movie;
  std::optional<Stage> stage;
  std::optional<Runtime> runtime;
  audio::AudioMixer mixer;

  explicit Fixture(const std::vector<std::uint8_t>& bytes, bool with_runtime = true) {
    swf::Diagnostic diagnostic;
    reader = swf::Reader::open(bytes, &diagnostic);
    if (!reader) {
      std::fprintf(stderr, "  reader: %s\n", diagnostic.message.c_str());
      return;
    }
    movie = reflash::buildMovieDefinition(*reader);
    if (!movie) {
      return;
    }
    stage.emplace(*movie);
    if (with_runtime) {
      runtime.emplace(*movie, *stage);
      runtime->setAudioMixer(&mixer);
      runtime->startPlayback();
    }
  }

  bool ok() const { return movie.has_value() && stage.has_value(); }
};

/// Calls `object.name(args...)`, the way a script would.
Atom call(Runtime& runtime, Atom object, std::string_view name,
          std::vector<Atom> args = {}) {
  return runtime.callFunction(runtime.getMember(object, name), object, args);
}

/// Mixes `frames` of audio and returns the peak of that chunk.
float mixPeak(audio::AudioMixer& mixer, std::size_t frames) {
  std::vector<float> buffer(frames * audio::kChannels, 0.0f);
  mixer.mix(buffer.data(), frames);
  return peakOf(buffer);
}

// --- decoders --------------------------------------------------------------

void testPcmDecode() {
  const auto samples = tone(64);
  const auto little = bytesOf(samples, false);
  const auto decoded = audio::decodePcm(little, 16, 1, false, samples.size());
  CHECK(decoded.size() == samples.size());
  CHECK(!decoded.empty() && decoded.front() == samples.front());

  const auto big = bytesOf(samples, true);
  const auto decoded_big = audio::decodePcm(big, 16, 1, true, samples.size());
  CHECK(decoded_big == decoded);

  // 8-bit PCM is unsigned with 128 as silence.
  const std::vector<std::uint8_t> eight{0, 128, 255};
  const auto decoded8 = audio::decodePcm(eight, 8, 1, false, 3);
  CHECK(decoded8.size() == 3);
  CHECK(decoded8[0] == -32768);
  CHECK(decoded8[1] == 0);
  CHECK(decoded8[2] == 32512);

  // Stereo interleaving keeps left/right apart.
  const std::vector<std::uint8_t> stereo_bytes = [] {
    std::vector<std::uint8_t> out;
    for (std::uint16_t value : {1000, -1000, 2000, -2000}) {
      out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
      out.push_back(static_cast<std::uint8_t>(value >> 8));
    }
    return out;
  }();
  const auto decoded_stereo = audio::decodePcm(stereo_bytes, 16, 2, false, 2);
  CHECK(decoded_stereo.size() == 4);
  CHECK(decoded_stereo[0] == 1000);
  CHECK(decoded_stereo[1] == -1000);
}

void testResample() {
  const auto samples = tone(220);  // 10 ms at 22 kHz
  const auto floats = audio::resampleTo44100(samples, 1, 22050);
  CHECK(floats.size() == samples.size() * 2 * audio::kChannels);
  CHECK(peakOf(floats) > 0.3f);

  // Resampling to the same rate is a plain conversion, not a stretch.
  const auto same = audio::resampleTo44100(samples, 1, audio::kSampleRate);
  CHECK(same.size() == samples.size() * audio::kChannels);
}

void testAdpcmDecode() {
  // A stream of zero codes keeps the header sample: that pins the block layout
  // (2-byte sample, 1-byte step index, then MSB-first codes).
  std::vector<std::uint8_t> data{0xE8, 0x03, 0x00};  // sample 1000, index 0
  data.resize(data.size() + 16, 0x00);
  const auto decoded = audio::decodeAdpcm(data, 4, 1, 16);
  CHECK(decoded.size() == 16);
  if (!decoded.empty()) {
    CHECK(std::abs(static_cast<int>(decoded.front()) - 1000) <= 1);
    CHECK(std::abs(static_cast<int>(decoded.back()) - 1000) <= 1);
  }

  // A run of positive codes must move the output away from the start value.
  std::vector<std::uint8_t> rising{0x00, 0x00, 0x00};
  rising.resize(rising.size() + 8, 0x77);  // 4-bit code 7 repeated
  const auto climbed = audio::decodeAdpcm(rising, 4, 1, 16);
  CHECK(climbed.size() == 16);
  if (climbed.size() == 16) {
    CHECK(climbed.back() > climbed.front());
  }

  // Every bit width the format allows must produce the requested count.
  for (const int bits : {2, 3, 4, 5}) {
    std::vector<std::uint8_t> stream{0x10, 0x00, 0x05};
    stream.resize(stream.size() + 32, 0x5A);
    const auto out = audio::decodeAdpcm(stream, bits, 2, 12);
    CHECK(out.size() == 24);  // sample_count counts frames, not samples
  }
}

void testDefineSoundDecode() {
  const auto samples = tone(441);  // 10 ms at 44.1 kHz
  const auto payload = bytesOf(samples, false);
  const auto tags = tagDefineSound(1, 3 /*PCM LE*/, 3 /*44.1 kHz*/, true, false,
                                   static_cast<std::uint32_t>(samples.size()), payload);
  auto tags_all = tags;
  appendTags(tags_all, tagShowFrame());
  Fixture fixture{buildMovie(swf::Rect{0, 0, 8000, 8000}, 30.0f, 1, tags_all), false};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  const auto* sound = fixture.movie->characters.findSound(1);
  CHECK(sound != nullptr);
  if (sound == nullptr) {
    return;
  }
  CHECK(sound->format == swf::SoundFormat::PcmLittleEndian);
  CHECK(sound->sample_rate == 44100);
  const auto decoded = audio::decodeDefineSound(*sound);
  CHECK(decoded.ok());
  CHECK(decoded.sound.frames() == samples.size());
  CHECK(peakOf(decoded.sound.samples) > 0.3f);
}

// --- mixer -----------------------------------------------------------------

void testMixerSoftLimit() {
  // Two copies of a loud tone sum past full scale; the limiter has to keep the
  // output inside [-1, 1] without parking the peaks at exactly 1.0.
  audio::AudioMixer mixer;
  auto sound = std::make_shared<audio::Sound>();
  const auto samples = tone(1000);
  sound->samples.resize(samples.size() * audio::kChannels);
  for (std::size_t i = 0; i < samples.size(); ++i) {
    const float value = static_cast<float>(samples[i]) / 32768.0f;
    sound->samples[i * 2] = value;
    sound->samples[i * 2 + 1] = value;
  }
  audio::ChannelOptions options;
  options.loops = 0;
  CHECK(mixer.start(sound, options) != 0);
  CHECK(mixer.start(sound, options) != 0);

  std::vector<float> buffer(512 * audio::kChannels, 0.0f);
  mixer.mix(buffer.data(), 512);
  float peak = 0.0f;
  for (std::size_t frame = 0; frame < 512; ++frame) {
    peak = std::max(peak, std::fabs(buffer[frame * audio::kChannels]));
  }
  CHECK(peak > 0.9f);
  // A hard clip would park the sum at exactly 1.0; the tanh knee stops short.
  CHECK(peak < 1.0f);
}

void testLimitPeakSoftLimitsOvershoot() {
  // MP3 reconstruction can exceed 0 dBFS; soft-limiting keeps samples in range
  // without flat-topping. Values below the knee pass through unchanged.
  constexpr float knee = 0.7f;
  std::vector<float> quiet{0.1f, -0.5f, 0.25f, -0.75f};
  reflash::audio::limitPeak(quiet);
  CHECK(quiet[0] == 0.1f);
  CHECK(quiet[1] == -0.5f);
  CHECK(quiet[2] == 0.25f);
  // -0.75 has magnitude 0.75 > knee 0.7, so it is soft-limited slightly:
  // magnitude shrinks toward knee but stays above it.
  CHECK(quiet[3] > -0.75f && quiet[3] < -knee);

  std::vector<float> loud{0.5f, -1.259f, 0.25f, 0.0f};
  reflash::audio::limitPeak(loud);
  // 0.5 and 0.25 are below the knee: unchanged.
  CHECK(loud[0] == 0.5f);
  CHECK(loud[2] == 0.25f);
  // -1.259 is over the knee: tanh-limited toward -1.0 but not beyond.
  CHECK(loud[1] > -1.0f && loud[1] < -knee);
}

void testMixerBasics() {
  audio::AudioMixer mixer;
  auto sound = std::make_shared<audio::Sound>();
  const auto samples = tone(1000);
  sound->samples.resize(samples.size() * audio::kChannels);
  for (std::size_t i = 0; i < samples.size(); ++i) {
    const float value = static_cast<float>(samples[i]) / 32768.0f;
    sound->samples[i * 2] = value;
    sound->samples[i * 2 + 1] = value;
  }

  audio::ChannelOptions options;
  options.loops = 0;  // play once
  const auto channel = mixer.start(sound, options);
  CHECK(channel != 0);
  CHECK(mixer.activeChannels() == 1);
  CHECK(mixPeak(mixer, 256) > 0.3f);

  // Volume and pan are live.
  mixer.setVolume(channel, 0.0f);
  CHECK(mixPeak(mixer, 256) == 0.0f);
  CHECK(mixer.volume(channel) == 0.0f);
  mixer.setVolume(channel, 1.0f);
  mixer.setPan(channel, -1.0f);
  CHECK(mixer.pan(channel) == -1.0f);

  // Silence from pan is only on the right channel.
  std::vector<float> buffer(64 * 2, 1.0f);
  mixer.mix(buffer.data(), 64);
  float right = 0.0f;
  for (std::size_t i = 0; i < 64; ++i) {
    right = std::max(right, std::fabs(buffer[i * 2 + 1]));
  }
  CHECK(right == 0.0f);

  // Playing past the end finishes the channel exactly once.
  mixer.setPan(channel, 0.0f);
  CHECK(mixPeak(mixer, 2000) >= 0.0f);
  const auto finished = mixer.takeFinished();
  CHECK(finished.size() == 1);
  CHECK(finished.size() == 1 && finished[0] == channel);
  CHECK(mixer.activeChannels() == 0);
  CHECK(mixer.takeFinished().empty());

  // stop() reports through takeStopped().
  const auto second = mixer.start(sound, options);
  mixer.stop(second);
  const auto stopped = mixer.takeStopped();
  CHECK(stopped.size() == 1 && stopped[0] == second);
  CHECK(mixer.activeChannels() == 0);
}

void testMixerLooping() {
  audio::AudioMixer mixer;
  auto sound = std::make_shared<audio::Sound>();
  sound->samples.assign(100 * audio::kChannels, 0.5f);

  audio::ChannelOptions twice;
  twice.loops = 2;
  (void)mixer.start(sound, twice);
  CHECK(mixPeak(mixer, 150) > 0.0f);
  CHECK(mixer.takeFinished().empty());
  (void)mixPeak(mixer, 60);  // past 200 frames: the second pass ended
  CHECK(mixer.takeFinished().size() == 1);

  audio::ChannelOptions forever;
  forever.loops = -1;
  (void)mixer.start(sound, forever);
  (void)mixPeak(mixer, 10000);
  CHECK(mixer.takeFinished().empty());
  CHECK(mixer.activeChannels() == 1);
}

void testMixerRange() {
  audio::AudioMixer mixer;
  auto sound = std::make_shared<audio::Sound>();
  sound->samples.assign(1000 * audio::kChannels, 0.5f);

  audio::ChannelOptions options;
  options.begin_frame = 400;
  options.end_frame = 500;
  options.loops = 0;
  (void)mixer.start(sound, options);
  CHECK(mixPeak(mixer, 50) > 0.0f);
  (void)mixPeak(mixer, 60);
  CHECK(mixer.takeFinished().size() == 1);
}

void testMixerStream() {
  audio::AudioMixer mixer;
  // Playback only starts once the pre-roll cushion is queued, so this block has
  // to be at least that long (see testStreamPreRollCushion).
  const std::size_t frames = audio::AudioMixer::kStreamPreRollFrames;
  auto block = std::make_shared<audio::Sound>();
  block->samples.assign(frames * audio::kChannels, 0.25f);
  mixer.queueStream(block);
  CHECK(mixer.streamFramesQueued() == frames);
  CHECK(mixPeak(mixer, 32) > 0.2f);
  CHECK(mixPeak(mixer, 32) > 0.2f);  // the next slice of the queued block
  CHECK(mixer.streamFramesQueued() == frames - 64);
}

// --- WAV output ------------------------------------------------------------

void testWavWriter() {
  const auto path = std::filesystem::temp_directory_path() / "reflash_audio_test.wav";
  {
    audio::WavWriter writer;
    CHECK(writer.open(path.string()));
    std::vector<float> buffer(100 * audio::kChannels);
    for (std::size_t i = 0; i < buffer.size(); ++i) {
      buffer[i] = (i % 2 == 0) ? 0.5f : -0.5f;
    }
    CHECK(writer.append(buffer.data(), 100));
    CHECK(writer.framesWritten() == 100);
    CHECK(writer.close());
  }

  std::ifstream in{path, std::ios::binary};
  std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in),
                                  std::istreambuf_iterator<char>()};
  in.close();
  CHECK(bytes.size() == 44 + 100 * 4);
  if (bytes.size() < 44) {
    return;
  }
  CHECK(std::memcmp(bytes.data(), "RIFF", 4) == 0);
  CHECK(std::memcmp(bytes.data() + 8, "WAVE", 4) == 0);
  CHECK(std::memcmp(bytes.data() + 36, "data", 4) == 0);
  const auto channels = *reinterpret_cast<const std::uint16_t*>(bytes.data() + 22);
  const auto rate = *reinterpret_cast<const std::uint32_t*>(bytes.data() + 24);
  CHECK(channels == 2);
  CHECK(rate == 44100);
  const auto first = *reinterpret_cast<const std::int16_t*>(bytes.data() + 44);
  CHECK(std::abs(first - 16384) <= 1);

  // Out-of-range samples are clipped, not wrapped.
  {
    audio::WavWriter writer;
    CHECK(writer.open(path.string()));
    const float loud[2] = {2.0f, -2.0f};
    CHECK(writer.append(loud, 1));
    CHECK(writer.close());
  }
  std::ifstream clipped{path, std::ios::binary};
  std::vector<std::uint8_t> clipped_bytes{std::istreambuf_iterator<char>(clipped),
                                          std::istreambuf_iterator<char>()};
  clipped.close();
  CHECK(clipped_bytes.size() == 48);
  if (clipped_bytes.size() == 48) {
    const auto left = *reinterpret_cast<const std::int16_t*>(clipped_bytes.data() + 44);
    const auto right = *reinterpret_cast<const std::int16_t*>(clipped_bytes.data() + 46);
    CHECK(left == 32767);
    CHECK(right <= -32767);
  }
  std::error_code ec;
  std::filesystem::remove(path, ec);
}

// --- SWF level -------------------------------------------------------------

/// A movie with one PCM sound character and a StartSound on frame 1.
std::vector<std::uint8_t> startSoundMovie(std::uint32_t in_point, std::uint32_t out_point) {
  const auto samples = tone(4410);  // 100 ms
  auto tags = tagDefineSound(1, 3, 3, true, false,
                             static_cast<std::uint32_t>(samples.size()), bytesOf(samples, false));
  appendTags(tags, tagStartSound(1, soundInfoBytes(in_point != 0, in_point, out_point != 0,
                                                   out_point, 1)));
  appendTags(tags, tagShowFrame());
  return buildMovie(swf::Rect{0, 0, 8000, 8000}, 30.0f, 1, tags);
}

void testStartSoundTag() {
  Fixture fixture{startSoundMovie(0, 0)};
  CHECK(fixture.ok());
  if (!fixture.ok() || !fixture.runtime.has_value()) {
    return;
  }
  CHECK(fixture.runtime->warnings().empty());
  CHECK(fixture.mixer.activeChannels() == 1);
  CHECK(mixPeak(fixture.mixer, 256) > 0.3f);

  // OutPoint ends the channel after 50 ms of the 100 ms sound.
  Fixture ranged{startSoundMovie(0, 2205)};
  CHECK(ranged.ok());
  if (!ranged.ok()) {
    return;
  }
  CHECK(ranged.mixer.activeChannels() == 1);
  (void)mixPeak(ranged.mixer, 2205 + 16);
  CHECK(ranged.mixer.takeFinished().size() == 1);
}

/// SOUNDINFO bits are read top-down after two reserved bits, so a plain
/// "play once, no multiple" tag is 0x10. Reading the flags one bit off turns
/// that into HasEnvelope and drops the tag, silencing whole movies.
void testSoundInfoFlags() {
  {
    // StartSound(sound 19, SoundInfo 0x10) as written by saaids ogood.swf.
    const std::uint8_t raw[] = {19, 0, 0x10};
    swf::Diagnostic diagnostic;
    const auto start = swf::parseStartSound(raw, &diagnostic);
    CHECK(start.has_value());
    if (!start.has_value()) {
      return;
    }
    CHECK(start->sound_id == 19);
    CHECK(start->info.sync_no_multiple);
    CHECK(!start->info.sync_stop);
    CHECK(!start->info.has_in_point);
    CHECK(!start->info.has_out_point);
    CHECK(start->info.loop_count == 1);  // play once
    CHECK(start->info.envelope.empty());
  }
  {
    const std::uint8_t raw[] = {7, 0, 0x20};
    const auto start = swf::parseStartSound(raw, nullptr);
    CHECK(start.has_value() && start->info.sync_stop && !start->info.sync_no_multiple);
  }
  {
    // InPoint | OutPoint | LoopCount, no envelope.
    std::vector<std::uint8_t> raw{3, 0, 0x07};
    for (std::uint8_t byte : {0x00, 0x11, 0x00, 0x00}) {  // in point 0x1100, LE
      raw.push_back(byte);
    }
    for (std::uint8_t byte : {0x00, 0x22, 0x00, 0x00}) {  // out point 0x2200, LE
      raw.push_back(byte);
    }
    raw.push_back(0x03);
    raw.push_back(0x00);  // loop count 3
    const auto start = swf::parseStartSound(raw, nullptr);
    CHECK(start.has_value());
    if (start.has_value()) {
      CHECK(start->info.has_in_point && start->info.in_point == 0x1100u);
      CHECK(start->info.has_out_point && start->info.out_point == 0x2200u);
      CHECK(start->info.loop_count == 3);
      CHECK(start->info.envelope.empty());
    }
  }
  {
    // HasEnvelope with one point.
    std::vector<std::uint8_t> raw{4, 0, 0x08, 0x04};  // env count 1 in the top 6 bits
    for (std::uint8_t byte : {0x00, 0x10, 0x00, 0x00}) {
      raw.push_back(byte);  // sample position 0x1000, LE
    }
    raw.push_back(0x00);
    raw.push_back(0x80);  // left 0x8000
    raw.push_back(0x00);
    raw.push_back(0x40);  // right 0x4000
    const auto start = swf::parseStartSound(raw, nullptr);
    CHECK(start.has_value());
    if (start.has_value()) {
      CHECK(start->info.envelope.size() == 1);
      CHECK(start->info.envelope[0].left == 0x8000);
      CHECK(start->info.envelope[0].right == 0x4000);
    }
  }
  {
    // DefineButtonSound with three populated triggers and no fourth slot.
    const std::uint8_t raw[] = {3, 0, 5, 0, 0x10, 6, 0, 0x10, 7, 0, 0x10};
    const auto sounds = swf::parseDefineButtonSound(raw, nullptr);
    CHECK(sounds.has_value());
    if (sounds.has_value()) {
      CHECK(sounds->up_to_over.has_value() && sounds->up_to_over->sound_id == 5);
      CHECK(sounds->over_to_down.has_value() && sounds->over_to_down->sound_id == 6);
      CHECK(sounds->down_to_over.has_value() && sounds->down_to_over->sound_id == 7);
      CHECK(!sounds->over_to_up.has_value());
    }
  }
}

void testStreamBlockTag() {
  // 8-bit mono PCM stream at 22 kHz; the head says 5512 but the payload is
  // resampled from the header's own rate, so only the format matters here.
  std::vector<std::uint8_t> pcm;
  for (int i = 0; i < 200; ++i) {
    pcm.push_back((i / 4) % 2 == 0 ? 200 : 60);
  }
  auto tags = tagSoundStreamHead(0 /*PCM BE*/, 3, 3, false, false, 200);
  appendTags(tags, tagSoundStreamBlock(pcm));
  appendTags(tags, tagShowFrame());
  Fixture fixture{buildMovie(swf::Rect{0, 0, 8000, 8000}, 30.0f, 1, tags)};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  CHECK(fixture.movie->stream_head.has_value());
  CHECK(!fixture.movie->frames.empty() && fixture.movie->frames[0].stream_block.has_value());
  const std::size_t queued = fixture.mixer.streamFramesQueued();
  CHECK(queued > 0);

  // The block is shorter than the pre-roll cushion, so playback is still held.
  CHECK(mixPeak(fixture.mixer, 64) == 0.0f);
  CHECK(fixture.mixer.streamUnderruns() == 0);

  // Once the cushion is reached the decoded PCM plays back.
  auto filler = std::make_shared<audio::Sound>();
  filler->samples.assign(audio::AudioMixer::kStreamPreRollFrames * audio::kChannels, 0.0f);
  fixture.mixer.queueStream(filler);
  float peak = 0.0f;
  for (int slice = 0; slice < 4; ++slice) {
    peak = std::max(peak, mixPeak(fixture.mixer, 64));
  }
  CHECK(peak > 0.05f);
  CHECK(fixture.mixer.streamUnderruns() == 0);
}

void testAvm1SoundObject() {
  const auto samples = tone(4410);
  auto tags = tagDefineSound(1, 3, 3, true, false,
                             static_cast<std::uint32_t>(samples.size()), bytesOf(samples, false));
  appendTags(tags, tagShowFrame());
  Fixture fixture{buildMovie(swf::Rect{0, 0, 8000, 8000}, 30.0f, 1, tags)};
  CHECK(fixture.ok());
  if (!fixture.ok() || !fixture.runtime.has_value()) {
    return;
  }
  auto& runtime = *fixture.runtime;
  auto& mixer = fixture.mixer;

  // A Sound object with nothing attached refuses to start.
  const auto idle = runtime.makeSoundObject(Atom::undefined());
  CHECK(reflash::avm1::isFunction(runtime.getMember(idle, "start")));
  (void)call(runtime, idle, "start");
  CHECK(mixer.activeChannels() == 0);
  CHECK(!runtime.warnings().empty());

  const auto sound = runtime.makeSoundObject(Atom::undefined());
  (void)call(runtime, sound, "attachSound", {Atom::makeInt(1)});
  (void)call(runtime, sound, "start");
  CHECK(mixer.activeChannels() == 1);
  CHECK(mixPeak(mixer, 256) > 0.3f);

  // Volume and pan are AVM1 percentages.
  (void)call(runtime, sound, "setVolume", {Atom::makeInt(25)});
  const auto volume = call(runtime, sound, "getVolume");
  CHECK(std::abs(volume.toNumber() - 25.0) < 0.001);
  (void)call(runtime, sound, "setPan", {Atom::makeInt(-100)});
  const auto pan = call(runtime, sound, "getPan");
  CHECK(std::abs(pan.toNumber() + 100.0) < 0.001);
  (void)call(runtime, sound, "setVolume", {Atom::makeInt(0)});
  CHECK(mixPeak(mixer, 256) == 0.0f);

  // stop() silences the channel and onSoundComplete does not fire.
  (void)call(runtime, sound, "setVolume", {Atom::makeInt(100)});
  (void)call(runtime, sound, "start");
  (void)call(runtime, sound, "stop");
  CHECK(mixer.takeStopped().size() == 1);

  // onSoundComplete fires once the sound runs out.
  int completions = 0;
  auto* script = static_cast<reflash::avm2::ScriptObject*>(sound.asObject());
  script->setProperty(nullptr, reflash::avm1::internName("onSoundComplete"),
                      reflash::avm1::FunctionObject::makeNative(
                          "onSoundComplete",
                          [&completions](Runtime&, Atom, std::span<const Atom>) {
                            ++completions;
                            return Atom::undefined();
                          }));
  (void)call(runtime, sound, "start");
  for (int i = 0; i < 40; ++i) {
    (void)mixPeak(mixer, 512);
    runtime.processAudio();
  }
  CHECK(completions == 1);

  // getDuration reports milliseconds for the attached sound.
  const auto duration = call(runtime, sound, "getDuration");
  CHECK(duration.toNumber() > 90.0 && duration.toNumber() < 110.0);
}

void testButtonSounds() {
  const auto samples = tone(441);
  auto tags = tagDefineSound(1, 3, 3, true, false,
                             static_cast<std::uint32_t>(samples.size()), bytesOf(samples, false));
  const auto shape = tagDefineShapeRect(2, swf::Rect{0, 4000, 0, 4000},
                                        swf::Rgba{255, 0, 0, 255});
  appendTags(tags, shape);
  ButtonSpec button;
  button.button_id = 3;
  button.records.push_back({0x01 /*up*/, 2, 1});
  appendTags(tags, tagDefineButton2(button));
  appendTags(tags, tagDefineButtonSound(
                       3, {std::pair<std::uint16_t, std::vector<std::uint8_t>>{
                               1, soundInfoBytes(false, 0, false, 0, 1)},
                           {0, {}}, {0, {}}, {0, {}}}));
  PlaceSpec place;
  place.depth = 1;
  place.character_id = 3;
  place.name = std::string{"btn"};
  appendTags(tags, tagPlaceObject2(place));
  appendTags(tags, tagShowFrame());

  Fixture fixture{buildMovie(swf::Rect{0, 0, 8000, 8000}, 30.0f, 1, tags)};
  CHECK(fixture.ok());
  if (!fixture.ok() || !fixture.runtime.has_value()) {
    return;
  }
  auto& runtime = *fixture.runtime;
  CHECK(fixture.mixer.activeChannels() == 0);

  // Rolling over the button (Up -> Over) plays the UpToOver sound.
  runtime.mouseMove(100.0, 100.0);
  CHECK(fixture.mixer.activeChannels() == 1);
  CHECK(mixPeak(fixture.mixer, 64) > 0.3f);
}

// --- real game assets (optional) -------------------------------------------

/// Decodes hoshi1's own MP3 sound when the test assets are present.
void testHoshiAssets() {
  const std::filesystem::path movie_path{"/tmp/hoshi1/main.swf"};
  if (!std::filesystem::exists(movie_path)) {
    std::printf("  (skipping hoshi1 asset check: %s not present)\n", movie_path.c_str());
    return;
  }
  std::ifstream in{movie_path, std::ios::binary};
  std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in),
                                  std::istreambuf_iterator<char>()};
  Fixture fixture{bytes, false};
  CHECK(fixture.ok());
  if (!fixture.ok()) {
    return;
  }
  CHECK(fixture.movie->characters.soundCount() == 1);
  const auto* sound = fixture.movie->characters.findSound(1);
  CHECK(sound != nullptr);
  if (sound == nullptr) {
    return;
  }
  CHECK(sound->format == swf::SoundFormat::Mp3);
  const auto decoded = audio::decodeDefineSound(*sound);
  CHECK(decoded.ok());
  // 52552 samples in the tag, plus MP3 encoder padding at 44.1 kHz.
  CHECK(decoded.sound.frames() > 50000);
  CHECK(decoded.sound.durationSeconds() > 1.0f);
  CHECK(peakOf(decoded.sound.samples) > 0.05f);

  // stg_1's se_block is the effect every piece press plays: it must decode to
  // full-scale stereo without clipping and with both channels carrying signal.
  const std::filesystem::path stage_path{"/tmp/hoshi1/stg_1.swf"};
  if (!std::filesystem::exists(stage_path)) {
    std::printf("  (skipping hoshi1 stage check: %s not present)\n", stage_path.c_str());
    return;
  }
  std::ifstream stage_in{stage_path, std::ios::binary};
  std::vector<std::uint8_t> stage_bytes{std::istreambuf_iterator<char>(stage_in),
                                        std::istreambuf_iterator<char>()};
  Fixture stage_fixture{stage_bytes, false};
  CHECK(stage_fixture.ok());
  if (!stage_fixture.ok()) {
    return;
  }
  const auto* se_block = stage_fixture.movie->characters.findSound(2);
  CHECK(se_block != nullptr);
  if (se_block == nullptr) {
    return;
  }
  const auto se_decoded = audio::decodeDefineSound(*se_block);
  CHECK(se_decoded.ok());
  CHECK(se_decoded.sound.frames() > 1000);
  // MP3 decoders overshoot full scale on transients, so the decoded peak is
  // only checked for audibility; the mixer is what keeps the device in range.
  const float se_peak = peakOf(se_decoded.sound.samples);
  CHECK(se_peak > 0.3f);
  float left_peak = 0.0f;
  float right_peak = 0.0f;
  for (std::size_t i = 0; i + 1 < se_decoded.sound.samples.size(); i += audio::kChannels) {
    left_peak = std::max(left_peak, std::fabs(se_decoded.sound.samples[i]));
    right_peak = std::max(right_peak, std::fabs(se_decoded.sound.samples[i + 1]));
  }
  CHECK(left_peak > 0.3f);
  CHECK(right_peak > 0.3f);

  audio::AudioMixer mixer;
  const auto se_channel =
      mixer.start(std::make_shared<audio::Sound>(se_decoded.sound), audio::ChannelOptions{});
  CHECK(se_channel != 0);
  float mixed_peak = 0.0f;
  for (int block = 0; block < 64; ++block) {
    mixed_peak = std::max(mixed_peak, mixPeak(mixer, 1024));
  }
  CHECK(mixed_peak > 0.3f);
  CHECK(mixed_peak <= 1.0f);
}

}  // namespace

/// Two consecutive SoundStreamBlocks from a real clip (allah1.swf, whose
/// SoundStreamHead2 declares MP3 at 44.1 kHz stereo). The bytes are inlined so
/// the regression reproduces without shipping the movie.
const char* const kStreamBlockHex[] = {
    "80040000fffb60640000018c1cd88518600000000d20a000010fccc975b98c000000003483000000f040000000108788"
    "8cfda21dddddc3818b00004444444773fe22018181818181be80606060f83e1f0c72e7ff50260f83e1ffc7e3f1f8fc7e"
    "7f3f9fd7f7800006e0662214261e53e620818840d2b84ded7b2ab347202d1e0e5028a5cc57dab5b5138530eb125df74c"
    "ad0f9cf614d523d451faffddb1c4ec119951af85d8c8533645572b9dcb4f23a2f7c42b5a6a4e7b8318b59775f8ffcb63"
    "98bdd7589bed0456a79163336ff2ef79876f95b16de9fb168011040013a0089e450a79e6d12194d5e0b03e9f10cea6e5"
    "058f7746a8b9521eedebb78eeda558beb10c80ba4a319f18df",
    "800d0000fffb30641880f21b3259d73cc00000000d20e000010a68bd67a7a4c99000003480000004f3c1ad52e47c6ff8"
    "9b373bb3353e56d5551fb0001800220129700c49a8a658a6e50c93440d012127e29114fc47037d62d2258fd4e68c95bd"
    "cf93dd0ff68d2839c7f84c36114dc6a8f02266e617886b334b37e99514864641dac8930107bff148b9c5b62378a5c000"
    "000090162bb326587728198d27cdec72fffb40640902f2762fd8c9ef626000000d200000010a6cc96746312b80000034"
    "8000000447b1deef5a4e968d37ecd171fb54fac1d1252cb3b3ab1bf3cbf611b1a9d429a53629794be8f2870b1e74de91"
    "e451ada47599d58cdef15ef8c38fb94623100023000ec3680c532195c11167c617bb7b9fa36e6e23479a87b3f2d64ba3"
    "91aa8d37f99dac7eaa0280344b66580410c8d302a44080500381b2304d86c8986d1a35dbb7fc3a464e74d3048820f618"
    "27ffc8cd2aa0fffb50640080f25c31db612962e000000d200000010b94bf658c3d298800003480000004005006080404"
    "d38c450384892230f98d3efc554f607b3108fb5b775efa1259d8a3ed56313ef5a23976b1a7281b5cbeec08ddd4a5f529"
    "938560f579aba4ebf4de6361eb6c4ff65b72667e280000002000602bf80ebba02001cf6944de2fbbee6f1bf6d45f07e3"
    "13c7e9eb35c21de7b2c2a95394dea5b1b2862a9399877830551da8321915052ca00c1f172745342cc8b24f510a10f8b7"
    "7b6dea27b37a753ff48d7dc657ec7074b25580010321",
    "800d0000fffb40640200f1e82edef1e31a6a00000d2000000108e8a57327a5298800003480000004002645007d8ceac5"
    "1065ab34c01048246089b25aa06ea317a15c3ac5cc198f5ea873a0f7c10b72342859b39182515cea7da6ab2f294077c5"
    "45801002016031bcd8dd78a515d2ea202c08d04cf147327f3098363a8f7e7ace4ba7880e33719c5f2b58aecf4a9a7926"
    "8306c8f54f7294271a911d42b6e79fce2c232e177d3b240355d5c4dc72b69b88008774178f0135b6b9e5fffb20640880"
    "f1b22ce6e8c61a6e00000d2000000106844b9fa1186738000034800000044efe0892ddffdfb9ea2f7198ff2bfcbf4f81"
    "ab435d13a488f4d1e5dd68421070510f7736b77d8ecd1dd236db00057831de1104980c2705885bf647b23649832c4a98"
    "4167fee2fefe7bc6383baf7b00edec18e1de1c748f7ffe2ab182282afffb30640200f1902c60e0c81a6800000d200000"
    "010690b1a3a32049b000003480000004f250047e7872f941ad44a72b0497a38ef8ae86fab5a1871ce40f982f338f44e7"
    "014ea73bfb37e5795cd20dc9d1aafecb2b77dae390017d88a51850c27420bd5149553f5ea2e2d1cacdc03b05911a9cda"
    "bab2154745bafc96a7219dcf488782244ab98adc98931586da0ea916e880117240b86b61077dcff3",
    "800d0000fffb20640a80f18e1cde01a9325000000d2000000106346381a308670800003480000004f7915b953eabff74"
    "ee0a95a06b72c381236a2575c0f1d1340732b3f6aa0400043648524006f7a4c046942e52e04ee1049765b07ea178546d"
    "9b87e67a86380ad58b8cf75bdccc5d6e23f673faefde55ce34e476b69b8c00f500080c3208f6fffb20640780f19329e4"
    "e8432a6e00000d20000001063cab8ba18ca9b800003480000004392b02dacd858b8551b635f5646337a36d3ba0cbb3bd"
    "7c76c95323d4b062d85b92f06e59425a69b4d251000ca0701d1cfc6d6a8b4323225239f0b0a9dcc654569b753948938a"
    "9a6f3772f44454e52a03c14def18fa15ce372b76b69c8001fffb30640400f1772364e846125e00000d20000001076cc1"
    "7ba62069a0000034800000046826017393052900804dd6b5cb5bed7ede6ccdd2f5dd111ad11ebf72c6c8f2e0e1e72f1f"
    "efad2b9b01a01a44271803679c060bb1b55516084dc260588b17194c75f3c3bb25714cba72383a080e56f1d1df4f37b0"
    "1bc28ce6e6a7699ddbaa7acc445a15fa133172d665b0002797992fd3afb7072204022d18",
    "800d0000fffb20640a80f1bb25e269252a5a00000d2000000106dcc39fa2a469b8000034800000043b65d1aa51631807"
    "453a7d0e55841f3d4699f7d96c6332888f6c2e5b94788c1cc958d9c2de96db1b718000cd53e41fbbcc91add48579893b"
    "fbfe936f4841277273dfe2fe1e5b0f5fe9fc3f742a7f8c7c3f3a5184bc0c928c6515f60b7596fffb30640200f19626e7"
    "e8682a5c00000d20000001065cbba7e19449b80000348000000436a36c001df062ef1864247d134d8d08abb76e2fe5f0"
    "8ea6cfefaba565551e851a7796ccb228a5061f1275b8bc026e154d9999596492440013726e008c624e5ce651a05684c5"
    "093752d463ed93a3abb3a9d364cc8ef539fedbbbb253e56720ad993aaa08ec9275dc002c10c24ce042ea5364a9b0b084"
    "903ffffb20640b00f1b22de4e0461a6e00000d200000010750bb75a4a469880000348000000491e6cff1e321939ffc63"
    "22276a5c5588ca62926abfffc69b70197f56815190ca2001a6ca4d055b0018950e16d916292d7b4c96cc3901d4f1f953"
    "d7faf26a68a58df176d4969168c554b6897c782dd4a5b164a17ccfffaa287a4d6ec280db",
    "800d0000fffb40640180f1f42e5de9891a6a00000d20000001092ca765a7bd69880000348000000452165cb0002ddd78"
    "f1663861f68f10f13e2ea10ad2386daba8fb5bc721783bed7f232a204701b8b079d335e7f0d2aec543e1488e17461ed1"
    "371ac0c800000008001740095cb08b4ca8b6b035c9a2e36ce8d91ea7658f0822e1ac292078de2ee0665f35f5eaad5ef9"
    "66b1f04a12aab8ea6a07d54d69a76ffe9c939d7f0ee697dddd78219689c00000000c60071850875a1693fffb4064068c"
    "f2982f58d1ec7a6200000d200000010958bd6247bda9800000348000000434c07c47463a0a92941007c3db9807078584"
    "df442827e65e83cbf58e1eb59aeffbbc609053cc56355929751a4b7cfc408f6c7acfbddf3ffb45c7c5bea4a4ce2f3c0a"
    "de212655002c08b8c9d096539e02ee6021322c6961e1bf2e62041d955ebd1710718feb78f464b59064d68be6262c3d80"
    "37c904c6b05b98e0f44d37279ba7734653569576a3ad17aa8accee7cfb3a51c0fffb60640086f32f32564b1892e00000"
    "0d200000010efcc94e0ce30b8000003480000004000000201565ed3c7596154ac0c42df0f229171c6e1d82d06999a2b3"
    "a212e8699f4b29353f9dbe7c3f189c8c5fd4fd34b6ff72ee1424c11426c7184145216f04202861a62ca2285626094271"
    "4a2814cb278be74a2e7dd95313149d34bcfa19f75a0797acbf21aedcc6584d56e0152c46a1f06a20bf69ff0cb6776506"
    "d59d478bfe4ae6dd4a92122748e441ce4db8e3b8cc242d698b4e44e0d65318854be4979bbbeadeb0c1c1889007488c91"
    "a02a53ae187b1f45e4ef44eec01450cd34a63516771c685c727f917cf54f228dcff778650fe59e5852d04924d8fd0c5e"
    "79c8100809",
};

std::vector<std::vector<std::uint8_t>> streamBlocks() {
  std::vector<std::vector<std::uint8_t>> blocks;
  for (const char* hex : kStreamBlockHex) {
    std::vector<std::uint8_t> bytes;
    for (std::size_t i = 0; hex[i] != 0 && hex[i + 1] != 0; i += 2) {
      bytes.push_back(static_cast<std::uint8_t>(std::stoul(std::string(hex + i, 2), nullptr, 16)));
    }
    blocks.push_back(std::move(bytes));
  }
  return blocks;
}

std::size_t leadingSilenceFrames(const audio::Sound& sound) {
  std::size_t frames = 0;
  while (frames < sound.frames() && sound.samples[frames * audio::kChannels] == 0.0f &&
         sound.samples[frames * audio::kChannels + 1] == 0.0f) {
    ++frames;
  }
  return frames;
}

void testStreamDecoderKeepsReservoir() {
  std::printf("StreamDecoder keeps the MP3 reservoir across blocks\n");
  const auto blocks = streamBlocks();
  CHECK(blocks.size() == 6);
  swf::SoundStreamHead head;
  head.format = swf::SoundFormat::Mp3;
  head.sample_rate = 44100;
  head.is_16_bit = true;
  head.is_stereo = true;
  head.sample_count = 3675;

  audio::StreamDecoder stream{head};
  std::size_t total = 0;
  std::size_t worst_silence = 0;
  std::size_t blocks_with_audio = 0;
  for (std::size_t i = 0; i < blocks.size(); ++i) {
    audio::Sound part;
    CHECK(stream.decode(blocks[i], part));
    total += part.frames();
    if (part.frames() > 0) {
      ++blocks_with_audio;
      if (i > 0) {
        worst_silence = std::max(worst_silence, leadingSilenceFrames(part));
      }
    }
  }
  std::printf("  one decoder: %zu frames over %zu blocks, worst leading silence %zu\n", total,
              blocks_with_audio, worst_silence);
  CHECK(blocks_with_audio >= 4);
  CHECK(total > 10000);
  CHECK(worst_silence < 200);

  // Restarting the decoder on every block throws the bit reservoir away, which
  // costs samples with libmpg123 (it emits a silent head per block) and corrupts
  // the first frames with minimp3. Both lose ground against one decoder.
  std::size_t restarted_total = 0;
  std::size_t restarted_silence = 0;
  for (const auto& block : blocks) {
    audio::StreamDecoder fresh{head};
    audio::Sound part;
    CHECK(fresh.decode(block, part));
    restarted_total += part.frames();
    restarted_silence = std::max(restarted_silence, leadingSilenceFrames(part));
  }
  std::printf("  restarted per block: %zu frames, worst leading silence %zu\n", restarted_total,
              restarted_silence);
  CHECK(restarted_total <= total);

  // reset() starts a new stream rather than replaying buffered bytes.
  audio::Sound after_reset;
  stream.reset();
  CHECK(stream.decode(blocks[3], after_reset));
  CHECK(stream.decode(blocks[4], after_reset));
  CHECK(after_reset.frames() > 0);
}

/// A decoder stops wherever the MP3 ends, so an unramped channel starts and
/// cuts at full gain: that step is the pop the browser reports at sound end
/// and on every loop seam. The mixer ramps both ends over a few milliseconds.
/// Streamed audio must not start before the pre-roll cushion is queued, and a
/// queue that runs dry must be counted instead of silently clicking.
void testStreamPreRollCushion() {
  auto makeStream = [](std::size_t frames) {
    auto sound = std::make_shared<audio::Sound>();
    sound->samples.assign(frames * audio::kChannels, 0.5f);
    return sound;
  };
  const auto peak = [](const std::vector<float>& samples) {
    float value = 0.0f;
    for (const float sample : samples) {
      value = std::max(value, std::abs(sample));
    }
    return value;
  };
  const auto clear = [](std::vector<float>& samples) {
    std::fill(samples.begin(), samples.end(), 0.0f);
  };

  audio::AudioMixer mixer;
  const std::size_t cushion = audio::AudioMixer::kStreamPreRollFrames;
  constexpr std::size_t kBlock = 1024;
  std::vector<float> out(kBlock * audio::kChannels, 0.0f);

  // Just under the cushion: the mixer stays silent instead of starting and
  // immediately starving.
  mixer.queueStream(makeStream(cushion - kBlock));
  mixer.mix(out.data(), kBlock);
  CHECK(mixer.streamUnderruns() == 0);
  CHECK(peak(out) == 0.0f);

  // Crossing the cushion starts playback with the queued audio intact.
  mixer.queueStream(makeStream(kBlock));
  clear(out);
  mixer.mix(out.data(), kBlock);
  CHECK(mixer.streamUnderruns() == 0);
  CHECK(std::abs(peak(out) - 0.5f) < 0.02f);

  // Draining the queue reports exactly one underrun, not one per buffer.
  clear(out);
  mixer.mix(out.data(), kBlock);  // 1023 frames still queued
  CHECK(mixer.streamUnderruns() == 0);
  mixer.mix(out.data(), kBlock);
  mixer.mix(out.data(), kBlock);
  CHECK(mixer.streamUnderruns() == 1);

  // A refilled queue pre-rolls again instead of resuming mid-buffer.
  mixer.queueStream(makeStream(cushion));
  clear(out);
  mixer.mix(out.data(), kBlock);
  CHECK(std::abs(peak(out) - 0.5f) < 0.02f);
}

void testMixerDeclicksChannelEnds() {
  audio::AudioMixer mixer;
  auto sound = std::make_shared<audio::Sound>();
  constexpr std::size_t kFrames = 4410;  // 100 ms of a steady 0.5
  sound->samples.assign(kFrames * audio::kChannels, 0.5f);

  audio::ChannelOptions options;
  options.loops = 0;
  options.pan = 0.0f;
  options.volume = 1.0f;
  const auto channel = mixer.start(sound, options);
  CHECK(channel != 0);

  std::vector<float> out(kFrames * audio::kChannels, 0.0f);
  mixer.mix(out.data(), kFrames);

  const float first = out[0];
  const float second = out[2];
  const float middle = out[(kFrames / 2) * audio::kChannels];
  const float last = out[(kFrames - 1) * audio::kChannels];
  CHECK(std::abs(first) < 0.02f);
  CHECK(second > first);
  // Constant-power panning puts 0.5 * cos(45 deg) on the left channel.
  CHECK(std::abs(middle - 0.5f * 0.70710678f) < 0.02f);
  CHECK(last < 0.02f);

  // No sample-to-sample step anywhere: a pop is a step, not a level.
  float worst_step = 0.0f;
  for (std::size_t i = 2; i < out.size(); i += 2) {
    worst_step = std::max(worst_step, std::abs(out[i] - out[i - 2]));
  }
  CHECK(worst_step < 0.02f);
}

/// The ramp must not swallow a short one-shot: a 10 ms click still reaches
/// full gain in its middle.
void testMixerDeclickKeepsShortSoundsAudible() {
  audio::AudioMixer mixer;
  auto sound = std::make_shared<audio::Sound>();
  constexpr std::size_t kFrames = 441;  // 10 ms
  sound->samples.assign(kFrames * audio::kChannels, 0.5f);

  audio::ChannelOptions options;
  options.loops = 0;
  const auto channel = mixer.start(sound, options);
  CHECK(channel != 0);

  std::vector<float> out(kFrames * audio::kChannels, 0.0f);
  mixer.mix(out.data(), kFrames);
  float peak = 0.0f;
  for (std::size_t i = 0; i < out.size(); i += 2) {
    peak = std::max(peak, std::abs(out[i]));
  }
  CHECK(peak > 0.32f);
  CHECK(std::abs(out[0]) < 0.02f);
  CHECK(out[(kFrames - 1) * audio::kChannels] < 0.02f);
}

int main() {
  testPcmDecode();
  testResample();
  testAdpcmDecode();
  testDefineSoundDecode();
  testMixerSoftLimit();
  testLimitPeakSoftLimitsOvershoot();
  testMixerBasics();
  testMixerDeclicksChannelEnds();
  testStreamPreRollCushion();
  testMixerDeclickKeepsShortSoundsAudible();
  testMixerLooping();
  testMixerRange();
  testMixerStream();
  testWavWriter();
  testStartSoundTag();
  testSoundInfoFlags();
  testStreamDecoderKeepsReservoir();
  testStreamBlockTag();
  testAvm1SoundObject();
  testButtonSounds();
  testHoshiAssets();

  if (g_failures == 0) {
    std::printf("audio: all checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "audio: %d check(s) failed\n", g_failures);
  return 1;
}
