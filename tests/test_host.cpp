#include <SDL.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "host/sdl_host.h"
#include "support/swf_builder.h"

namespace {

int g_failures = 0;

void check(bool passed, const char* expression, int line) {
  if (!passed) {
    std::fprintf(stderr, "  FAIL (line %d): %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using namespace reflash::test;

/// A two-frame movie whose first frame traces and moves a square right.
std::vector<std::uint8_t> testMovie() {
  auto tags = tagSetBackground({0, 0, 0});
  appendTags(tags, tagDefineShapeRect(5, swf::Rect{0, 1000, 0, 1000}, swf::Rgba{255, 0, 0, 255}));

  std::vector<std::uint8_t> actions;
  appendTags(actions, actionPushStrings({"host frame1"}));
  appendTags(actions, actionSimple(0x26));  // Trace
  appendTags(tags, tagDoAction(actions));

  PlaceSpec place;
  place.depth = 1;
  place.character_id = 5;
  appendTags(tags, tagPlaceObject2(place));
  appendTags(tags, tagShowFrame());

  // Frame 2 moves the square, so a stalled playhead is visible in the pixels.
  PlaceSpec move = place;
  move.move = true;
  swf::Matrix matrix;
  matrix.translate_x = 2000;
  move.matrix = matrix;
  appendTags(tags, tagPlaceObject2(move));
  appendTags(tags, tagShowFrame());

  return buildMovie(swf::Rect{0, 4000, 0, 4000}, 24.0f, 2, tags);
}

void testHeadlessRunAdvancesFrames() {
  const auto dir = std::filesystem::temp_directory_path() / "reflash-host-test";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir);
  const auto path = dir / "host.swf";
  const auto bytes = testMovie();
  {
    std::ofstream out{path, std::ios::binary};
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
  }

  reflash::host::Options options;
  options.movie = path;
  options.video_driver = "dummy";
  options.max_frames = 3;
  options.trace = false;

  reflash::host::SdlHost host{options};
  std::string open_error;
  const bool opened = host.open(&open_error);
  if (!opened) {
    std::fprintf(stderr, "  open: %s\n", open_error.c_str());
  }
  CHECK(opened);
  if (!opened) {
    return;
  }
  CHECK(host.stage().width() == 200);
  CHECK(host.stage().height() == 200);

  const int code = host.run();
  CHECK(code == 0);
  CHECK(host.framesAdvanced() == 3);
  // Frame 1's DoAction ran at startup and again on each pass of the timeline.
  const auto& traces = host.runtime().traceLog();
  CHECK(!traces.empty());
  CHECK(std::all_of(traces.begin(), traces.end(),
                    [](const std::string& line) { return line == "host frame1"; }));
  CHECK(host.runtime().warnings().empty());
  for (const auto& warning : host.runtime().warnings()) {
    std::fprintf(stderr, "    %s\n", warning.c_str());
  }

  std::filesystem::remove_all(dir, error);
}

/// A one-frame movie with a 100 ms PCM sound started by a StartSound tag.
std::vector<std::uint8_t> soundMovie() {
  std::vector<std::uint8_t> pcm;
  for (int i = 0; i < 4410; ++i) {
    const std::int16_t value = (i / 16) % 2 == 0 ? 24000 : -24000;
    pcm.push_back(static_cast<std::uint8_t>(value & 0xFF));
    pcm.push_back(static_cast<std::uint8_t>(value >> 8));
  }
  auto tags = tagDefineSound(1, 3, 3, true, false, 4410, pcm);
  appendTags(tags, tagStartSound(1, soundInfoBytes(false, 0, false, 0, 1)));
  appendTags(tags, tagShowFrame());
  return buildMovie(swf::Rect{0, 4000, 0, 4000}, 24.0f, 1, tags);
}

/// Reads a 16-bit WAV back as raw samples.
struct Wav {
  std::uint32_t rate{0};
  std::uint16_t channels{0};
  std::vector<std::int16_t> samples;

  static Wav read(const std::filesystem::path& path) {
    Wav wav;
    std::ifstream in{path, std::ios::binary};
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in),
                                    std::istreambuf_iterator<char>()};
    if (bytes.size() < 44) {
      return wav;
    }
    wav.channels = *reinterpret_cast<const std::uint16_t*>(bytes.data() + 22);
    wav.rate = *reinterpret_cast<const std::uint32_t*>(bytes.data() + 24);
    const auto* samples = reinterpret_cast<const std::int16_t*>(bytes.data() + 44);
    const auto count = (bytes.size() - 44) / sizeof(std::int16_t);
    wav.samples.assign(samples, samples + count);
    return wav;
  }

  int peak() const {
    int value = 0;
    for (const auto sample : samples) {
      value = std::max(value, std::abs(static_cast<int>(sample)));
    }
    return value;
  }
};

void testRecordWavAndFrames() {
  const auto dir = std::filesystem::temp_directory_path() / "reflash-host-record";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir);
  const auto movie_path = dir / "sound.swf";
  {
    const auto bytes = soundMovie();
    std::ofstream out{movie_path, std::ios::binary};
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
  }

  reflash::host::Options options;
  options.movie = movie_path;
  options.video_driver = "dummy";
  options.max_frames = 6;
  options.trace = false;
  options.record_wav = dir / "audio.wav";
  options.dump_frames = dir / "frames";

  {
    reflash::host::SdlHost host{options};
    std::string open_error;
    const bool opened = host.open(&open_error);
    if (!opened) {
      std::fprintf(stderr, "  open: %s\n", open_error.c_str());
    }
    CHECK(opened);
    if (!opened) {
      return;
    }
    CHECK(host.run() == 0);
    CHECK(host.framesAdvanced() == 6);
    // Six frames at 24 fps is a quarter second of audio at 44.1 kHz.
    CHECK(host.audioFramesPulled() == 11025);
    CHECK(host.framesDumped() == 6);
    CHECK(std::filesystem::exists(dir / "frames" / "frame_0001.ppm"));
    CHECK(std::filesystem::exists(dir / "frames" / "frame_0006.ppm"));
  }  // the host closes the WAV on destruction

  const auto wav = Wav::read(dir / "audio.wav");
  CHECK(wav.channels == 2);
  CHECK(wav.rate == 44100);
  CHECK(wav.samples.size() == 11025 * 2);
  CHECK(wav.peak() > 3000);  // the tone is audible, not silence

  std::filesystem::remove_all(dir, error);
}

/// A button covering the stage with an UpToOver sound.
std::vector<std::uint8_t> clickMovie() {
  std::vector<std::uint8_t> pcm;
  for (int i = 0; i < 4410; ++i) {
    const std::int16_t value = (i / 16) % 2 == 0 ? 24000 : -24000;
    pcm.push_back(static_cast<std::uint8_t>(value & 0xFF));
    pcm.push_back(static_cast<std::uint8_t>(value >> 8));
  }
  auto tags = tagDefineSound(1, 3, 3, true, false, 4410, pcm);
  appendTags(tags, tagDefineShapeRect(2, swf::Rect{0, 4000, 0, 4000}, swf::Rgba{200, 0, 0, 255}));
  ButtonSpec button;
  button.button_id = 3;
  button.records.push_back({0x01, 2, 1});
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
  return buildMovie(swf::Rect{0, 4000, 0, 4000}, 24.0f, 1, tags);
}

void testClickPlaysButtonSound() {
  const auto dir = std::filesystem::temp_directory_path() / "reflash-host-click";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir);
  const auto movie_path = dir / "click.swf";
  {
    const auto bytes = clickMovie();
    std::ofstream out{movie_path, std::ios::binary};
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
  }

  reflash::host::Options options;
  options.movie = movie_path;
  options.video_driver = "dummy";
  options.max_frames = 6;
  options.trace = false;
  options.record_wav = dir / "click.wav";

  {
    reflash::host::SdlHost host{options};
    std::string open_error;
    const bool opened = host.open(&open_error);
    if (!opened) {
      std::fprintf(stderr, "  open: %s\n", open_error.c_str());
    }
    CHECK(opened);
    if (!opened) {
      return;
    }

    // Inject the click the way the window system would: motion into the button,
    // then a left press. The loop dispatches both before advancing a frame.
    SDL_Event motion{};
    motion.type = SDL_MOUSEMOTION;
    motion.motion.x = 50;
    motion.motion.y = 50;
    CHECK(SDL_PushEvent(&motion) == 1);
    SDL_Event press{};
    press.type = SDL_MOUSEBUTTONDOWN;
    press.button.button = SDL_BUTTON_LEFT;
    press.button.x = 50;
    press.button.y = 50;
    CHECK(SDL_PushEvent(&press) == 1);

    CHECK(host.run() == 0);
    CHECK(host.runtime().warnings().empty());
  }

  const auto wav = Wav::read(dir / "click.wav");
  CHECK(wav.samples.size() == 11025 * 2);
  CHECK(wav.peak() > 3000);

  std::filesystem::remove_all(dir, error);
}

void testMissingFileFails() {
  reflash::host::Options options;
  options.movie = "/nonexistent/movie.swf";
  options.video_driver = "dummy";
  reflash::host::SdlHost host{options};
  std::string open_error;
  CHECK(!host.open(&open_error));
  CHECK(!open_error.empty());
}

}  // namespace

int main() {
  testHeadlessRunAdvancesFrames();
  testRecordWavAndFrames();
  testClickPlaysButtonSound();
  testMissingFileFails();

  if (g_failures == 0) {
    std::printf("host: all checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "host: %d check(s) failed\n", g_failures);
  return 1;
}
