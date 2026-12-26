// Headless driver for interactive movies: ticks the movie and injects stage
// mouse events on a script, so a flow can be reproduced without a window.
//
//   probe <movie.swf> t20 move:276,318 click:276,318 t30 click:166,148 t60 end
//
// Commands: `tN` ticks N times (33 ms each), `move:X,Y`, `down:`, `up:`,
// `click:X,Y` (move, press, release, then one tick), `frame` prints the root
// frame, `goto:N`/`gotos:N` jump the root playhead (play/stop), `tree` dumps the display list, `drawitems` dumps every drawn object
// with its matrices and stage quad, `shot:FILE.ppm` writes the surface,
// `scan` brute-forces screen hotspots, `wav:FILE` starts mixing audio into a
// WAV, `warnings` prints the runtime's ActionScript warnings, `end` prints the
// final root frame.

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <execinfo.h>
#include <filesystem>
#include <algorithm>
#include <functional>
#include <string>
#include <utility>
#include <vector>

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
                           : node.isButton()   ? "button"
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

/// One block per text object: definition geometry, layout flags and run
/// offsets, so a misaligned label can be traced to the tag that placed it.
void dumpTexts(Stage& stage) {
  const auto& characters = stage.movie().characters;
  int found = 0;

  std::function<void(reflash::DisplayObject&, const Mat2D&, int)> walk =
      [&](reflash::DisplayObject& node, const Mat2D& parent, int indent) {
        const Mat2D world = parent * node.transform();
        if (node.isText()) {
          std::string label(indent * 2, ' ');
          label += node.name().empty() ? "<anon>" : node.name();
          const Mat2D& m = node.transform();
          std::printf("%s text id=%u d=%u world=(a=%.3f b=%.3f c=%.3f d=%.3f tx=%.2f ty=%.2f)\n",
                      label.c_str(), static_cast<unsigned>(node.characterId()),
                      static_cast<unsigned>(node.depth()), static_cast<double>(world.a),
                      static_cast<double>(world.b), static_cast<double>(world.c),
                      static_cast<double>(world.d), static_cast<double>(world.tx),
                      static_cast<double>(world.ty));
          if (const auto* edit = characters.findEditText(node.characterId())) {
            std::printf("  edit bounds=(%.2f,%.2f)-(%.2f,%.2f) align=%d margins=%u/%u "
                        "font_height=%.2f font_id=%u class='%s' text='%s'\n",
                        edit->bounds.xmin * kTwip, edit->bounds.ymin * kTwip,
                        edit->bounds.xmax * kTwip, edit->bounds.ymax * kTwip,
                        static_cast<int>(edit->align),
                        static_cast<unsigned>(edit->left_margin),
                        static_cast<unsigned>(edit->right_margin),
                        edit->font_height * kTwip, static_cast<unsigned>(edit->font_id),
                        edit->font_class.c_str(), edit->initial_text.c_str());
          } else if (const auto* text = characters.findText(node.characterId())) {
            std::printf("  static bounds=(%.2f,%.2f)-(%.2f,%.2f) matrix=(a=%.3f b=%.3f c=%.3f "
                        "d=%.3f tx=%.2f ty=%.2f) runs=%zu\n",
                        text->bounds.xmin * kTwip, text->bounds.ymin * kTwip,
                        text->bounds.xmax * kTwip, text->bounds.ymax * kTwip,
                        static_cast<double>(text->text_matrix.scale_x),
                        static_cast<double>(text->text_matrix.rotate_skew0),
                        static_cast<double>(text->text_matrix.rotate_skew1),
                        static_cast<double>(text->text_matrix.scale_y),
                        static_cast<double>(text->text_matrix.translate_x) * kTwip,
                        static_cast<double>(text->text_matrix.translate_y) * kTwip,
                        text->runs.size());
            for (const auto& run : text->runs) {
              std::int32_t advance = 0;
              for (const auto& glyph : run.glyphs) {
                advance += glyph.advance;
              }
              const auto* font = characters.findFont(run.font_id);
              std::printf("    run x=%.2f y=%.2f h=%.2f glyphs=%zu advance=%.2f font=%u "
                          "em=%u ascent=%d layout=%d\n",
                          run.x_offset * kTwip, run.y_offset * kTwip,
                          run.text_height * kTwip, run.glyphs.size(), advance * kTwip,
                          static_cast<unsigned>(run.font_id),
                          font != nullptr ? static_cast<unsigned>(font->emSquare()) : 0u,
                          font != nullptr ? static_cast<int>(font->layout.ascent) : -1,
                          font != nullptr && font->layout.present ? 1 : 0);
            }
          }
          (void)m;
          ++found;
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
  std::printf("%d text objects\n", found);
}

/// A clickable cell of a hoshi1-style board: a duplicated clip parked at a
/// depth that encodes its grid cell (y*1000 + x) and at least 90000.
struct BoardCell {
  double x{0.0};
  double y{0.0};
  std::uint32_t depth{0};
};

/// Walks the display list for board cells, in stage pixels.
void collectBoardCells(reflash::DisplayObject& node, const reflash::Mat2D& parent,
                       std::vector<BoardCell>& out) {
  const reflash::Mat2D world = parent * node.transform();
  if (auto* clip = dynamic_cast<reflash::MovieClipObject*>(&node);
      clip != nullptr && clip->depth() >= 90000 && clip->visible()) {
    out.push_back(BoardCell{static_cast<double>(world.tx) + 16.0,
                            static_cast<double>(world.ty) + 16.0,
                            static_cast<std::uint32_t>(clip->depth())});
    return;
  }
  if (auto* container = dynamic_cast<reflash::DisplayObjectContainer*>(&node)) {
    for (const auto& child : container->children()) {
      collectBoardCells(*child, world, out);
    }
  }
}

}  // namespace

/// Renders an AVM1 value for the `var:` probe command.
std::string describeValue(reflash::avm1::Runtime& runtime, reflash::Atom value, int depth = 0) {
  if (value.isUndefined()) return "undefined";
  if (value.isNull()) return "null";
  if (value.isBool()) return value.asBool() ? "true" : "false";
  if (value.isInt()) return std::to_string(value.asInt());
  if (value.isDouble()) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%g", value.asDouble());
    return buffer;
  }
  if (depth >= 2) return "object";
  const auto length = runtime.getMember(value, "length");
  if (length.isNumber()) {
    const int count = static_cast<int>(length.isInt() ? length.asInt()
                                                     : static_cast<int>(length.asDouble()));
    std::string out = "[";
    for (int i = 0; i < count && i < 64; ++i) {
      if (i != 0) out += ", ";
      out += describeValue(runtime, runtime.getMember(value, std::to_string(i)), depth + 1);
    }
    return out + "]";
  }
  return "object";
}

namespace {
void onTerminate() {
  void* frames[40];
  const int count = ::backtrace(frames, 40);
  std::fprintf(stderr, "terminate backtrace:\n");
  ::backtrace_symbols_fd(frames, count, 2);
  std::abort();
}
}  // namespace

int main(int argc, char** argv) {
  std::set_terminate(onTerminate);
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
  if (std::getenv("REFLASH_TRACE_LOG") != nullptr) {
    runtime.setTraceSink([](std::string_view line) {
      std::printf("trace: %.*s\n", static_cast<int>(line.size()), line.data());
    });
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
      const auto ct = clip->colorTransform();
      if (ct.mul_a != 1.0f || ct.add_a != 0.0f) {
        std::printf("        alpha=%.3f+%.3f\n", static_cast<double>(ct.mul_a),
                    static_cast<double>(ct.add_a));
      }
      if (auto* container = dynamic_cast<reflash::DisplayObjectContainer*>(&node)) {
        for (const auto& child : container->children()) {
          dump(*child, indent + 1);
        }
      }
    } else {
      const char* kind = node.isButton()     ? "button"
                         : node.isShape()    ? "shape"
                         : node.isText()     ? "text"
                         : node.isBitmap()   ? "bitmap"
                                             : "other";
      const auto ct = node.colorTransform();
      std::printf("%s id=%u d=%u (%s) xy=(%.1f,%.1f)%s\n", label.c_str(),
                  static_cast<unsigned>(node.characterId()), node.depth(), kind,
                  static_cast<double>(node.transform().tx),
                  static_cast<double>(node.transform().ty),
                  (ct.mul_a != 1.0f || ct.add_a != 0.0f) ? " alpha!" : "");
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
    } else if (command.rfind("auto", 0) == 0) {
      // Clears a board stage the way a player would: click every cell once,
      // letting the fall animation run between clicks. `autoN` caps the clicks.
      const int budget = command.size() > 4 ? std::atoi(command.c_str() + 4) : 60;
      // A stage is loaded into main.swf between frames 20 ("stagein") and 34;
      // frame 39 ("stageclear") is the clear. Wait for the stage playhead.
      for (int i = 0; i < 240 && root_frame() < 29; ++i) {
        tick();
      }
      std::printf("auto: stage frame %u\n", static_cast<unsigned>(root_frame()));
      std::vector<std::pair<long, long>> clicked;
      int clicks = 0;
      int idle = 0;
      while (clicks < budget && idle < 40) {
        if (root_frame() >= 39) {
          std::printf("auto: stage cleared after %d clicks -> frame %u\n", clicks,
                      static_cast<unsigned>(root_frame()));
          break;
        }
        std::vector<BoardCell> cells;
        collectBoardCells(stage.root(), reflash::Mat2D::identity(), cells);
        const BoardCell* next = nullptr;
        for (const auto& cell : cells) {
          const auto key = std::make_pair(std::lround(cell.x), std::lround(cell.y));
          if (std::find(clicked.begin(), clicked.end(), key) == clicked.end()) {
            next = &cell;
            break;
          }
        }
        if (next == nullptr) {
          // Mid-animation the cells sit somewhere new; let them settle.
          tick();
          ++idle;
          continue;
        }
        idle = 0;
        clicked.emplace_back(std::lround(next->x), std::lround(next->y));
        const double x = next->x;
        const double y = next->y;
        const auto depth = next->depth;
        runtime.mouseMove(x, y);
        runtime.mouseDown();
        runtime.mouseUp();
        ++clicks;
        std::printf("auto: click %d at (%.0f,%.0f) depth=%u frame=%u\n", clicks, x, y, depth,
                    static_cast<unsigned>(root_frame()));
        for (int i = 0; i < 4; ++i) {
          tick();
        }
      }
      std::printf("auto: %d clicks, root frame %u\n", clicks,
                  static_cast<unsigned>(root_frame()));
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
      std::printf("stream queued=%zu frames underruns=%zu\n", mixer.streamFramesQueued(),
                  mixer.streamUnderruns());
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
    } else if (command.rfind("ppm=", 0) == 0) {
      const std::string path = command.substr(4);
      const Surface& surface = stage.surface();
      if (surface.empty() || !surface.writePPM(path)) {
        std::printf("ppm: cannot write %s\n", path.c_str());
      } else {
        std::printf("ppm: wrote %s (%dx%d)\n", path.c_str(), surface.width(),
                    surface.height());
      }
    } else if (command == "drawitems") {
      dumpDrawItems(stage, backend);
    } else if (command.rfind("glyphs:", 0) == 0) {
      const auto font_id = static_cast<std::uint16_t>(std::atoi(command.c_str() + 7));
      const auto* font = stage.movie().characters.findFont(font_id);
      if (font == nullptr) {
        std::printf("no font %u\n", static_cast<unsigned>(font_id));
      } else {
        std::printf("font %u em=%d layout=%d ascent=%d glyphs=%zu\n",
                    static_cast<unsigned>(font_id), static_cast<int>(font->emSquare()),
                    font->layout.present ? 1 : 0, static_cast<int>(font->layout.ascent),
                    font->glyphs.size());
        for (std::size_t i = 0; i < font->glyphs.size() && i < 8; ++i) {
          const swf::Rect& b = font->glyphs[i].bounds;
          std::printf("  glyph %zu x=(%d..%d) y=(%d..%d)\n", i, b.xmin, b.xmax, b.ymin, b.ymax);
        }
      }
    } else if (command.rfind("raw:", 0) == 0) {
      // Dumps the payload of every tag whose code and first u16 match, for
      // byte-level checks of a suspect record.
      const auto spec = command.substr(4);
      const auto colon = spec.find(':');
      const auto code = static_cast<std::uint16_t>(std::atoi(spec.substr(0, colon).c_str()));
      const auto id = static_cast<std::uint16_t>(std::atoi(spec.substr(colon + 1).c_str()));
      auto walker = reader->walker();
      while (auto header = walker.next()) {
        if (static_cast<std::uint16_t>(header->code) == 39) {
          // DefineSprite: id(2), frameCount(2), then a nested tag stream.
          const auto sprite = walker.payload(*header);
          if (sprite.size() < 4) {
            continue;
          }
          swf::TagWalker nested{sprite.subspan(4)};
          while (auto inner = nested.next()) {
            if (static_cast<std::uint16_t>(inner->code) != code) {
              continue;
            }
            const auto payload = nested.payload(*inner);
            if (payload.size() < 2 || ((payload[0] << 8) | payload[1]) != id) {
              continue;
            }
            std::printf("sprite tag %u id %u len %zu\n", static_cast<unsigned>(code),
                        static_cast<unsigned>(id), payload.size());
            for (std::size_t i = 0; i < payload.size(); ++i) {
              std::printf("%02x%s", payload[i], (i + 1) % 32 == 0 ? "\n" : " ");
            }
            std::printf("\n");
          }
          continue;
        }
        if (static_cast<std::uint16_t>(header->code) != code) {
          continue;
        }
        const auto payload = walker.payload(*header);
        if (payload.size() < 2 || ((payload[0] << 8) | payload[1]) != id) {
          continue;
        }
        std::printf("tag %u id %u len %zu\n", static_cast<unsigned>(code),
                    static_cast<unsigned>(id), payload.size());
        for (std::size_t i = 0; i < payload.size(); ++i) {
          std::printf("%02x%s", payload[i], (i + 1) % 32 == 0 ? "\n" : " ");
        }
        std::printf("\n");
      }
    } else if (command.rfind("snd:", 0) == 0) {
      // Decode one DefineSound and report rate, channels and true duration, so
      // a wrong sample rate or a truncated MP3 shows up without listening.
      const auto id = static_cast<std::uint16_t>(std::atoi(command.c_str() + 4));
      const auto* sound = movie->characters.findSound(id);
      if (sound == nullptr) {
        std::printf("no sound %u\n", static_cast<unsigned>(id));
      } else {
        const auto decoded = reflash::audio::decodeDefineSound(*sound);
        float peak = 0.0f;
        for (const float sample : decoded.sound.samples) {
          peak = std::max(peak, std::abs(sample));
        }
        std::printf("sound %u: header rate=%u ch=%u count=%u bytes=%zu\n",
                    static_cast<unsigned>(id), sound->sample_rate,
                    static_cast<unsigned>(sound->channels()), sound->sample_count,
                    sound->data.size());
        std::printf("  decoded frames=%zu duration=%.3fs peak=%.3f%s\n",
                    decoded.sound.frames(),
                    static_cast<double>(decoded.sound.durationSeconds()), peak,
                    decoded.error.empty() ? "" : " error=");
        if (!decoded.error.empty()) {
          std::printf("%s\n", decoded.error.c_str());
        }
      }
    } else if (command.rfind("frames:", 0) == 0) {
      // Per-frame DoAction blocks of the root timeline (id 0) or a sprite.
      const auto id = static_cast<std::uint16_t>(std::atoi(command.c_str() + 7));
      const std::vector<swf::TimelineFrame>* timeline = nullptr;
      if (id == 0) {
        timeline = &movie->frames;
      } else if (const auto* sprite = movie->characters.findSprite(id)) {
        timeline = &sprite->frames;
      }
      if (timeline == nullptr) {
        std::printf("no timeline %u\n", static_cast<unsigned>(id));
      } else {
        for (std::size_t f = 0; f < timeline->size(); ++f) {
          const auto& frame = (*timeline)[f];
          if (frame.actions.empty()) {
            continue;
          }
          for (const auto& action : frame.actions) {
            std::printf("frame %zu action %zu bytes:\n", f + 1, action.size());
            for (std::size_t i = 0; i < action.size(); ++i) {
              const std::uint8_t b = action[i];
              std::printf("%s%02x%s", b >= 32 && b < 127 ? "'" : " ",
                          b >= 32 && b < 127 ? static_cast<int>(b) : static_cast<int>(b),
                          (i + 1) % 24 == 0 ? "\n" : "");
            }
            std::printf("\n");
          }
        }
      }
    } else if (command == "textcheck") {
      // Compares each static text's declared TextBounds against the ink the
      // renderer actually produces: the pair should agree when glyph layout is
      // placed correctly.
      int checked = 0;
      double worst = 0.0;
      std::function<void(reflash::DisplayObject&)> walk = [&](reflash::DisplayObject& node) {
        if (node.isText()) {
          auto& text = static_cast<reflash::TextDisplayObject&>(node);
          const auto* definition = stage.movie().characters.findText(node.characterId());
          if (const auto* render = text.textRender(1.0f, stage.movie().characters)) {
            if (definition != nullptr) {
              const auto to_px = [](std::int32_t twips) {
                return static_cast<double>(twips) * kTwip;
              };
              const double dx = std::abs(to_px(render->bounds.xmin) - to_px(definition->bounds.xmin));
              const double dy = std::abs(to_px(render->bounds.ymin) - to_px(definition->bounds.ymin));
              const double dw = std::abs(to_px(render->bounds.width()) -
                                         to_px(definition->bounds.width()));
              const double dh = std::abs(to_px(render->bounds.height()) -
                                         to_px(definition->bounds.height()));
              const double err = std::max(std::max(dx, dy), std::max(dw, dh));
              worst = std::max(worst, err);
              std::printf("text id=%u declared=(%.1f,%.1f %.1fx%.1f) raster=(%.1f,%.1f %.1fx%.1f) "
                          "err=%.1f\n",
                          static_cast<unsigned>(node.characterId()),
                          to_px(definition->bounds.xmin), to_px(definition->bounds.ymin),
                          to_px(definition->bounds.width()), to_px(definition->bounds.height()),
                          to_px(render->bounds.xmin), to_px(render->bounds.ymin),
                          to_px(render->bounds.width()), to_px(render->bounds.height()), err);
              ++checked;
            }
          }
        }
        if (node.isContainer()) {
          for (const auto& child :
               static_cast<reflash::DisplayObjectContainer&>(node).children()) {
            walk(*child);
          }
        }
      };
      for (const auto& child : stage.root().children()) {
        walk(*child);
      }
      std::printf("%d texts checked, worst error %.1f px\n", checked, worst);
    } else if (command == "chars") {
      const auto& dictionary = stage.movie().characters;
      for (std::uint16_t id = 1; id < 400; ++id) {
        const char* kind = dictionary.findButton(id) != nullptr  ? "button"
                           : dictionary.findSprite(id) != nullptr ? "sprite"
                           : dictionary.findShape(id) != nullptr  ? "shape"
                           : dictionary.findText(id) != nullptr   ? "text"
                           : dictionary.findEditText(id) != nullptr ? "edit"
                           : dictionary.findSound(id) != nullptr  ? "sound"
                                                                  : nullptr;
        if (kind == nullptr) {
          continue;
        }
        std::printf("  id=%u %s", static_cast<unsigned>(id), kind);
        if (const auto* button = dictionary.findButton(id)) {
          std::printf(" records=%zu", button->records.size());
        }
        std::printf("\n");
      }
    } else if (command == "texts") {
      dumpTexts(stage);
    } else if (command.rfind("var:", 0) == 0) {
      // `var:_root.clear_list` prints an AVM1 variable, expanding arrays and
      // plain objects a few levels deep so save data can be inspected.
      const std::string path = command.substr(4);
      const auto value = runtime.getVariable(path, {}, reflash::Atom::undefined());
      std::printf("%s = %s\n", path.c_str(), describeValue(runtime, value).c_str());
    } else if (command == "frame") {
      std::printf("root frame %u\n", static_cast<unsigned>(root_frame()));
    } else if (command.rfind("goto:", 0) == 0 || command.rfind("gotos:", 0) == 0) {
      // Jump the root playhead, then run one frame so placements and the
      // frame script take effect. `goto:N` plays, `gotos:N` stops.
      const bool play = command.rfind("gotos:", 0) != 0;
      const int target = std::atoi(command.c_str() + (play ? 5 : 6));
      const bool moved = play ? stage.root().gotoAndPlay(static_cast<std::uint16_t>(target))
                              : stage.root().gotoAndStop(static_cast<std::uint16_t>(target));
      tick();
      std::printf("goto %d %s -> root frame %u\n", target, moved ? "ok" : "failed",
                  static_cast<unsigned>(root_frame()));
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
