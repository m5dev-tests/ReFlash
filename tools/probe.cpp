// Headless driver for interactive movies: ticks the movie and injects stage
// mouse events on a script, so a flow can be reproduced without a window.
//
//   probe <movie.swf> t20 move:276,318 click:276,318 t30 click:166,148 t60 end
//
// Commands: `tN` ticks N times (33 ms each), `move:X,Y`, `down:`, `up:`,
// `click:X,Y` (move, press, release, then one tick), `frame` prints the root
// frame, `tree` dumps the display list, `drawitems` dumps every drawn object
// with its matrices and stage quad, `shot:FILE.ppm` writes the surface,
// `scan` brute-forces screen hotspots, `wav:FILE` starts mixing audio into a
// WAV, `warnings` prints the runtime's ActionScript warnings, `end` prints the
// final root frame.

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>

#include "avm/avm1/clip.h"
#include "media/audio.h"
#include "render/displaylist.h"
#include "render/sw/backend_sw.h"
#include "swf/reader.h"

using namespace reflash;
using namespace reflash::avm1;

namespace {

constexpr float kTwip = 1.0f / 20.0f;

struct InkBounds {
  float x0{0.0f};
  float y0{0.0f};
  float x1{0.0f};
  float y1{0.0f};
};

/// One line per drawn object: character, name, the quad it covers on stage.
void dumpDrawItems(Stage& stage, Backend& backend) {
  const auto& characters = stage.movie().characters;
  const Mat2D zoom = Mat2D::scaling(stage.scale(), stage.scale());
  int drawn = 0;

  std::function<void(reflash::DisplayObject&, const Mat2D&, int)> walk =
      [&](reflash::DisplayObject& node, const Mat2D& parent, int indent) {
        if (!node.visible()) {
          return;
        }
        const Mat2D world = parent * node.transform();
        const Mat2D placed = zoom * world;
        std::string label(indent * 2, ' ');
        label += node.name().empty() ? "<anon>" : node.name();
        const char* kind = node.isShape()      ? "shape"
                           : node.isText()     ? "text"
                           : node.isBitmap()   ? "bitmap"
                           : node.isMovieClip() ? "clip"
                                                : "container";
        // Local ink bounds in stage pixels, plus the unit square the draw item
        // maps to those bounds (that product is the emitted quad).
        std::optional<InkBounds> bounds;
        if (node.isShape()) {
          if (const auto* raster =
                  static_cast<reflash::ShapeObject&>(node).raster(stage.scale(), &characters);
              raster != nullptr && !raster->surface.empty()) {
            bounds = InkBounds{static_cast<float>(raster->bounds.xmin) * kTwip,
                                static_cast<float>(raster->bounds.ymin) * kTwip,
                                static_cast<float>(raster->bounds.xmax) * kTwip,
                                static_cast<float>(raster->bounds.ymax) * kTwip};
          }
        } else if (node.isText()) {
          if (const auto* text = static_cast<reflash::TextDisplayObject&>(node).textRender(
                  stage.scale(), characters);
              text != nullptr && !text->surface.empty()) {
            bounds = InkBounds{static_cast<float>(text->bounds.xmin) * kTwip,
                                static_cast<float>(text->bounds.ymin) * kTwip,
                                static_cast<float>(text->bounds.xmax) * kTwip,
                                static_cast<float>(text->bounds.ymax) * kTwip};
          }
        } else if (node.isBitmap()) {
          if (const auto* bitmap = static_cast<reflash::BitmapObject&>(node).bitmap();
              bitmap != nullptr && !bitmap->empty()) {
            bounds = InkBounds{0.0f, 0.0f, static_cast<float>(bitmap->width()),
                                static_cast<float>(bitmap->height())};
          }
        }
        const Mat2D& m = node.transform();
        if (bounds.has_value()) {
          const Vec2 p0 = placed.apply(Vec2{bounds->x0, bounds->y0});
          const Vec2 p1 = placed.apply(Vec2{bounds->x1, bounds->y0});
          const Vec2 p2 = placed.apply(Vec2{bounds->x1, bounds->y1});
          const Vec2 p3 = placed.apply(Vec2{bounds->x0, bounds->y1});
          std::printf(
              "%s %s id=%u d=%u local=(%.2f,%.2f)-(%.2f,%.2f) m=(a=%.3f b=%.3f c=%.3f d=%.3f "
              "tx=%.2f ty=%.2f) world=(tx=%.2f ty=%.2f) quad=(%.1f,%.1f)(%.1f,%.1f)(%.1f,%.1f)"
              "(%.1f,%.1f)\n",
              label.c_str(), kind, static_cast<unsigned>(node.characterId()),
              static_cast<unsigned>(node.depth()), static_cast<double>(bounds->x0),
              static_cast<double>(bounds->y0), static_cast<double>(bounds->x1),
              static_cast<double>(bounds->y1), static_cast<double>(m.a), static_cast<double>(m.b),
              static_cast<double>(m.c), static_cast<double>(m.d), static_cast<double>(m.tx),
              static_cast<double>(m.ty), static_cast<double>(world.tx),
              static_cast<double>(world.ty), static_cast<double>(p0.x), static_cast<double>(p0.y),
              static_cast<double>(p1.x), static_cast<double>(p1.y), static_cast<double>(p2.x),
              static_cast<double>(p2.y), static_cast<double>(p3.x), static_cast<double>(p3.y));
          ++drawn;
        }
        if (node.isContainer()) {
          for (const auto& child :
               static_cast<reflash::DisplayObjectContainer&>(node).children()) {
            walk(*child, world, indent + 1);
          }
        }
      };

  for (const auto& child : stage.root().children()) {
    walk(*child, Mat2D{}, 0);
  }
  std::printf("%d draw items\n", drawn);
  (void)backend;
}

}  // namespace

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
  audio::AudioMixer mixer;
  runtime.setAudioMixer(&mixer);
  std::optional<audio::WavWriter> wav;
  const double samples_per_tick =
      static_cast<double>(audio::kSampleRate) / std::max(1.0, static_cast<double>(movie->frame_rate));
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
  const auto tick = [&runtime, &stage, &backend, &mixer, &wav, samples_per_tick, &tick_count,
                     trace_ticks]() {
    if (trace_ticks) {
      std::fprintf(stderr, "[probe] tick %d\n", tick_count);
    }
    ++tick_count;
    runtime.advance(33.0);
    stage.advanceFrame();
    stage.render(backend);
    runtime.processAudio();
    if (wav.has_value()) {
      const auto frames = static_cast<std::size_t>(
          std::llround(static_cast<double>(tick_count) * samples_per_tick) -
          static_cast<double>(wav->framesWritten()));
      if (frames > 0) {
        std::vector<float> samples(frames * audio::kChannels);
        mixer.mix(samples.data(), frames);
        (void)wav->append(samples.data(), frames);
      }
    }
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
    } else if (command.rfind("wav:", 0) == 0) {
      wav.emplace();
      if (!wav->open(command.c_str() + 4)) {
        std::fprintf(stderr, "probe: cannot write %s\n", command.c_str() + 4);
        return 1;
      }
    } else if (command == "warnings") {
      for (const auto& warning : runtime.warnings()) {
        std::printf("warning: %s\n", warning.c_str());
      }
      std::printf("%zu warnings\n", runtime.warnings().size());
    } else if (command == "drawitems") {
      dumpDrawItems(stage, backend);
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
