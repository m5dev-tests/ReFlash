#include <algorithm>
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
  testMissingFileFails();

  if (g_failures == 0) {
    std::printf("host: all checks passed\n");
    return 0;
  }
  std::fprintf(stderr, "host: %d check(s) failed\n", g_failures);
  return 1;
}
