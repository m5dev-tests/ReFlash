// Headless driver for interactive movies: ticks the movie and injects stage
// mouse events on a script, so a flow can be reproduced without a window.
//
//   probe <movie.swf> t20 move:276,318 click:276,318 t30 click:166,148 t60 end
//
// Commands: `tN` ticks N times (33 ms each), `move:X,Y`, `down:`, `up:`,
// `click:X,Y` (move, press, release, then one tick), `frame` prints the root
// frame, `tree` dumps the display list, `shot:FILE.ppm` writes the surface,
// `scan` brute-forces screen hotspots, `end` prints the final root frame.

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>

#include "avm/avm1/clip.h"
#include "render/displaylist.h"
#include "render/sw/backend_sw.h"
#include "swf/reader.h"

using namespace reflash;
using namespace reflash::avm1;

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: probe <movie.swf> <script...>\n");
    return 2;
  }
  const auto reader = swf::Reader::openFile(argv[1]);
  if (!reader.has_value()) {
    std::fprintf(stderr, "probe: cannot read %s\n", argv[1]);
    return 1;
  }
  auto movie = buildMovieDefinition(*reader);
  if (!movie.has_value()) {
    std::fprintf(stderr, "probe: cannot build %s\n", argv[1]);
    return 1;
  }

  Stage stage{*movie};
  Runtime runtime{*movie, stage};
  BackendSW backend;
  // Mirror the player: relative loadMovie paths resolve next to the movie.
  const std::filesystem::path movie_path{argv[1]};
  runtime.setMovieIdentity(movie_path.string());
  runtime.setMovieBase(movie_path.parent_path());
  std::error_code size_error;
  const auto movie_bytes = std::filesystem::file_size(movie_path, size_error);
  if (!size_error) {
    runtime.setMovieBytes(static_cast<std::size_t>(movie_bytes));
  }
  runtime.installHooks();

  int tick_count = 0;
  const bool trace_ticks = std::getenv("REFLASH_TRACE_TICKS") != nullptr;
  const auto tick = [&runtime, &stage, &backend, &tick_count, trace_ticks]() {
    if (trace_ticks) {
      std::fprintf(stderr, "[probe] tick %d\n", tick_count);
    }
    ++tick_count;
    runtime.advance(33.0);
    stage.advanceFrame();
    stage.render(backend);
  };
  const auto root_frame = [&stage]() { return stage.root().currentFrame(); };

  std::function<void(reflash::DisplayObject&, int)> dump = [&](reflash::DisplayObject& node,
                                                               int indent) {
    std::string label(indent * 2, ' ');
    label += node.name().empty() ? "<anon>" : node.name();
    if (auto* clip = dynamic_cast<reflash::MovieClipObject*>(&node)) {
      const auto& m = clip->transform();
      std::printf("%s id=%u d=%u frame=%u/%u xy=(%.0f,%.0f) rot=%.1f hook=%d %s%s\n",
                  label.c_str(), static_cast<unsigned>(clip->characterId()), clip->depth(),
                  static_cast<unsigned>(clip->currentFrame()),
                  static_cast<unsigned>(clip->totalFrames()),
                  static_cast<double>(m.tx), static_cast<double>(m.ty),
                  std::atan2(static_cast<double>(m.b), static_cast<double>(m.a)) * 57.29577951308232,
                  clip->frameScriptHook() != nullptr ? 1 : 0,
                  clip->isPlaying() ? "play" : "stop",
                  clip->visible() ? "" : " hidden");
      if (auto* container = dynamic_cast<reflash::DisplayObjectContainer*>(&node)) {
        for (const auto& child : container->children()) {
          dump(*child, indent + 1);
        }
      }
    } else {
      std::printf("%s id=%u d=%u (not a clip)\n", label.c_str(),
                  static_cast<unsigned>(node.characterId()), node.depth());
    }
  };

  std::printf("root=%p frames=%u\n", static_cast<const void*>(&stage.root()),
              static_cast<unsigned>(stage.root().totalFrames()));
  bool quit = false;
  for (int i = 2; i < argc && !quit; ++i) {
    const std::string command = argv[i];
    if (command == "end") {
      std::printf("root frame %u\n", static_cast<unsigned>(root_frame()));
      quit = true;
    } else if (command == "scan") {
      // Brute-force the interactive hotspots of the current screen: click a
      // grid and report every point that changes the root frame.
      const auto before = root_frame();
      bool found = false;
      for (int y = 10; y < 400 && !found; y += 10) {
        for (int x = 10; x < 550 && !found; x += 10) {
          runtime.mouseMove(static_cast<double>(x), static_cast<double>(y));
          runtime.mouseDown();
          runtime.mouseUp();
          tick();
          if (root_frame() != before) {
            std::printf("hotspot %d,%d -> frame %u\n", x, y,
                        static_cast<unsigned>(root_frame()));
            found = true;
          }
        }
      }
      if (!found) {
        std::printf("no hotspot found (frame %u)\n", static_cast<unsigned>(root_frame()));
      }
    } else if (command.rfind("shot:", 0) == 0) {
      std::FILE* file = std::fopen(command.c_str() + 5, "wb");
      if (file == nullptr) {
        std::fprintf(stderr, "probe: cannot write %s\n", command.c_str() + 5);
        return 1;
      }
      const auto& surface = stage.surface();
      std::fprintf(file, "P6\n%d %d\n255\n", surface.width(), surface.height());
      for (int y = 0; y < surface.height(); ++y) {
        for (int x = 0; x < surface.width(); ++x) {
          const auto pixel = surface.getPixel(x, y);
          std::fputc(pixel.r, file);
          std::fputc(pixel.g, file);
          std::fputc(pixel.b, file);
        }
      }
      std::fclose(file);
    } else if (command == "tree") {
      dump(stage.root(), 0);
    } else if (command == "diag") {
      const auto& chars = movie->characters;
      std::printf("skipped=%zu\n", movie->skipped_characters.size());
      for (const auto& skipped : movie->skipped_characters) {
        std::printf("  skipped: %s (offset %zu)\n", skipped.message.c_str(), skipped.offset);
      }
      for (std::uint16_t id = 1; id < 400; ++id) {
        if (const auto* shape = chars.findShape(id)) {
          std::printf("  shape id=%u bounds=(%d,%d,%d,%d) records=%zu\n", id, shape->bounds.xmin,
                      shape->bounds.ymin, shape->bounds.xmax, shape->bounds.ymax,
                      shape->records.size());
        }
        if (const auto* morph = chars.findMorphShape(id)) {
          std::printf("  morph id=%u bounds=(%d,%d,%d,%d) start_records=%zu end_records=%zu\n", id,
                      morph->bounds.xmin, morph->bounds.ymin, morph->bounds.xmax,
                      morph->bounds.ymax, morph->start.records.size(),
                      morph->end.records.size());
        }
      }
    } else if (command == "frame") {
      std::printf("root frame %u\n", static_cast<unsigned>(root_frame()));
    } else if (command.rfind("t", 0) == 0 && command.size() > 1 &&
               std::isdigit(static_cast<unsigned char>(command[1])) != 0) {
      const int count = std::atoi(command.c_str() + 1);
      for (int n = 0; n < count; ++n) {
        tick();
      }
    } else {
      const auto colon = command.find(':');
      if (colon == std::string::npos) {
        std::fprintf(stderr, "probe: unknown command '%s'\n", command.c_str());
        return 2;
      }
      const std::string verb = command.substr(0, colon);
      const std::string coords = command.substr(colon + 1);
      // `down:`/`up:` without coordinates keep the current pointer position.
      if (!coords.empty()) {
        const auto comma = coords.find(',');
        const double x = std::atof(coords.c_str());
        const double y = comma == std::string::npos ? 0.0 : std::atof(coords.c_str() + comma + 1);
        runtime.mouseMove(x, y);
      }
      if (verb == "click" || verb == "down") {
        runtime.mouseDown();
      }
      if (verb == "click" || verb == "up") {
        runtime.mouseUp();
      }
      if (verb == "click") {
        tick();
      }
    }
  }
  // The movie keeps running after the script so late loads can finish.
  for (int n = 0; n < 30; ++n) {
    tick();
  }
  std::printf("root frame %u\n", static_cast<unsigned>(root_frame()));
  return 0;
}
