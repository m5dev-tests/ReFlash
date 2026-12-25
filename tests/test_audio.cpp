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
  auto block = std::make_shared<audio::Sound>();
  block->samples.assign(64 * audio::kChannels, 0.25f);
  mixer.queueStream(block);
  CHECK(mixer.streamFramesQueued() == 64);
  CHECK(mixPeak(mixer, 32) > 0.2f);
  CHECK(mixPeak(mixer, 32) > 0.2f);  // the second half of the queued block
  CHECK(mixPeak(mixer, 32) == 0.0f);
  CHECK(mixer.streamFramesQueued() == 0);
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
  CHECK(fixture.mixer.streamFramesQueued() > 0);
  CHECK(mixPeak(fixture.mixer, 64) > 0.1f);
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

int main() {
  testPcmDecode();
  testResample();
  testAdpcmDecode();
  testDefineSoundDecode();
  testMixerSoftLimit();
  testLimitPeakSoftLimitsOvershoot();
  testMixerBasics();
  testMixerLooping();
  testMixerRange();
  testMixerStream();
  testWavWriter();
  testStartSoundTag();
  testSoundInfoFlags();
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
