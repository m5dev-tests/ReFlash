#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "avm/avm1/clip.h"
#include "avm/avm2/interp.h"
#include "avm/native/bitmap_natives.h"
#include "avm/native/display_natives.h"
#include "avm/native/text_natives.h"
#include "render/backend.h"
#include "render/displaylist.h"
#include "render/rasterizer.h"
#include "render/surface.h"
#include "render/sw/backend_sw.h"
#include "swf/abc.h"
#include "swf/reader.h"
#include "swf/shape.h"
#include "swf/tags.h"

namespace {

struct Options {
  std::string input;
  std::string output;
  float scale{1.0f};
  std::optional<std::uint16_t> shape_id;
  /// Frame-by-frame mode: number of frames to render (0 = single image mode).
  int frames{0};
  std::string out_dir{"."};
};

void usage() {
  std::fprintf(stderr,
               "usage: swfrender <input.swf> <output.ppm> [--scale N] [--shape ID] [--no-stroke]\n"
               "       swfrender <input.swf> --frames N [--out-dir DIR] [--scale N]\n"
               "  --scale N     zoom on top of 20 twips per pixel (default 1.0)\n"
               "  --shape ID    render only the DefineShape* with that character id\n"
               "  --frames N    render N timeline frames to DIR/frame_0001.ppm, ...\n"
               "  --out-dir DIR directory for --frames output (default '.')\n");
}

bool parseOptions(int argc, char** argv, Options& options) {
  if (argc < 2) {
    return false;
  }
  options.input = argv[1];
  int first_flag = 2;
  if (argc > 2 && std::string_view{argv[2]}.rfind("--", 0) != 0) {
    options.output = argv[2];
    first_flag = 3;
  }
  for (int i = first_flag; i < argc; ++i) {
    const std::string_view flag = argv[i];
    if (flag == "--scale" && i + 1 < argc) {
      options.scale = std::strtof(argv[++i], nullptr);
    } else if (flag == "--shape" && i + 1 < argc) {
      options.shape_id = static_cast<std::uint16_t>(std::strtoul(argv[++i], nullptr, 10));
    } else if (flag == "--frames" && i + 1 < argc) {
      options.frames = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
    } else if (flag == "--out-dir" && i + 1 < argc) {
      options.out_dir = argv[++i];
    } else if (flag == "--no-stroke") {
      // handled by the caller through draw_strokes
    } else {
      return false;
    }
  }
  if (options.input.empty() || options.scale <= 0.0f) {
    return false;
  }
  return options.frames > 0 || !options.output.empty();
}

/// Renders `options.frames` timeline frames through the display list.
int renderFrames(const swf::Reader& reader, const Options& options) {
  swf::Diagnostic diagnostic;
  auto movie = reflash::buildMovieDefinition(reader, &diagnostic);
  if (!movie) {
    std::fprintf(stderr, "%s\n", diagnostic.message.c_str());
    return 1;
  }

  reflash::Stage stage(*movie);
  stage.setScale(options.scale);
  // Device text prefers a real system font in the player; tests keep the
  // deterministic built-in font.
  if (reflash::deviceFontHasFreetype()) {
    reflash::setDeviceFontMode(reflash::DeviceFontMode::System);
  }

  // Compile the first DoABC block so timeline scripts can drive the clip.
  std::optional<swf::AbcFile> abc;
  std::unique_ptr<reflash::avm2::Vm> vm;
  std::unique_ptr<reflash::avm2::DisplayBridge> bridge;
  std::unique_ptr<reflash::avm2::BitmapBridge> bitmaps;
  std::unique_ptr<reflash::avm2::TextBridge> text;
  if (!movie->abc_blocks.empty()) {
    const auto& block = movie->abc_blocks.front();
    abc = swf::parseAbcFromTag(block.code, block.payload, &diagnostic);
    if (!abc) {
      std::fprintf(stderr, "abc: %s\n", diagnostic.message.c_str());
    } else {
      vm = std::make_unique<reflash::avm2::Vm>(*abc);
      vm->setTraceSink([](std::string_view line) {
        std::printf("trace: %.*s\n", static_cast<int>(line.size()), line.data());
      });
      bridge = std::make_unique<reflash::avm2::DisplayBridge>(*vm, stage);
      bridge->setSymbolClasses(movie->symbol_classes);
      bridge->install();
      bitmaps = std::make_unique<reflash::avm2::BitmapBridge>(*vm, *bridge, stage);
      bitmaps->install();
      text = std::make_unique<reflash::avm2::TextBridge>(*vm, *bridge, stage);
      text->install();
      bridge->bindDocumentClass();
      for (std::size_t i = 0; i < abc->scripts.size(); ++i) {
        const auto result = vm->runScript(static_cast<std::uint32_t>(i));
        if (!result.ok()) {
          std::fprintf(stderr, "script %zu: %s\n", i, result.message.c_str());
        }
      }
    }
  }

  // ActionScript 1/2: install the runtime so frame actions, clip events,
  // buttons, setInterval and variable-bound text work without ABC.
  std::unique_ptr<reflash::avm1::Runtime> avm1;
  if (movie->abc_blocks.empty()) {
    avm1 = std::make_unique<reflash::avm1::Runtime>(*movie, stage);
    avm1->setTraceSink([](std::string_view line) {
      std::printf("trace: %.*s\n", static_cast<int>(line.size()), line.data());
    });
    avm1->installHooks();
    stage.root().rebuild();
  }

  std::error_code error;
  std::filesystem::create_directories(options.out_dir, error);
  if (error) {
    std::fprintf(stderr, "cannot create %s: %s\n", options.out_dir.c_str(),
                 error.message().c_str());
    return 1;
  }

  reflash::BackendSW backend;
  for (int frame = 1; frame <= options.frames; ++frame) {
    stage.render(backend);
    char name[32];
    std::snprintf(name, sizeof name, "frame_%04d.ppm", frame);
    const auto path = std::filesystem::path(options.out_dir) / name;
    if (!stage.surface().writePPM(path)) {
      std::fprintf(stderr, "cannot write %s\n", path.string().c_str());
      return 1;
    }
    std::printf("%s: frame %d/%d (%ux%u)\n", path.string().c_str(), frame, options.frames,
                static_cast<unsigned>(stage.width()), static_cast<unsigned>(stage.height()));
    if (avm1) {
      const double frame_ms = movie->frame_rate > 0.0f ? 1000.0 / movie->frame_rate : 0.0;
      avm1->advance(frame_ms);
    }
    stage.advanceFrame();
  }
  if (avm1) {
    for (const auto& warning : avm1->warnings()) {
      std::fprintf(stderr, "avm1: %s\n", warning.c_str());
    }
  }
  stage.releaseTextures(backend);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  Options options;
  if (!parseOptions(argc, argv, options)) {
    usage();
    return 2;
  }
  bool draw_strokes = true;
  for (int i = 3; i < argc; ++i) {
    if (std::string_view{argv[i]} == "--no-stroke") {
      draw_strokes = false;
    }
  }

  swf::Diagnostic diagnostic;
  const auto reader = swf::Reader::openFile(options.input, &diagnostic);
  if (!reader) {
    std::fprintf(stderr, "%s: %s (at byte %zu)\n", options.input.c_str(),
                 diagnostic.message.c_str(), diagnostic.offset);
    return 1;
  }

  if (options.frames > 0) {
    return renderFrames(*reader, options);
  }

  reflash::RasterOptions raster_options;
  raster_options.scale = options.scale;
  raster_options.draw_strokes = draw_strokes;

  const float pixels_per_twip = options.scale / 20.0f;
  std::vector<std::pair<swf::Shape, swf::TagHeader>> shapes;
  swf::TagWalker walker{reader->tagStream()};
  while (const auto tag = walker.next()) {
    if (!swf::isDefineShape(tag->code)) {
      continue;
    }
    const auto payload = walker.payload(*tag);
    swf::Diagnostic shape_diagnostic;
    auto shape = swf::parseShape(payload, tag->code, &shape_diagnostic);
    if (!shape) {
      std::fprintf(stderr, "shape tag %u: %s (at byte %zu)\n",
                   static_cast<unsigned>(tag->code), shape_diagnostic.message.c_str(),
                   shape_diagnostic.offset);
      continue;
    }
    if (options.shape_id && shape->character_id != *options.shape_id) {
      continue;
    }
    shapes.emplace_back(std::move(*shape), *tag);
  }
  if (walker.failed()) {
    std::fprintf(stderr, "tag walk failed: %s\n", walker.diagnostic().message.c_str());
    return 1;
  }
  if (shapes.empty()) {
    std::fprintf(stderr, "no DefineShape tags matched\n");
    return 1;
  }

  const auto& header = reader->header();
  if (options.shape_id) {
    const auto result = reflash::rasterizeShape(shapes.front().first, raster_options, &diagnostic);
    if (!result) {
      std::fprintf(stderr, "%s\n", diagnostic.message.c_str());
      return 1;
    }
    if (!result->surface.writePPM(options.output)) {
      std::fprintf(stderr, "cannot write %s\n", options.output.c_str());
      return 1;
    }
    std::printf("%s: shape %u, %dx%d px\n", options.output.c_str(),
                static_cast<unsigned>(shapes.front().first.character_id),
                result->surface.width(), result->surface.height());
    return 0;
  }

  const int stage_width = std::max(
      1, static_cast<int>(static_cast<float>(header.frame_size.width()) * pixels_per_twip));
  const int stage_height = std::max(
      1, static_cast<int>(static_cast<float>(header.frame_size.height()) * pixels_per_twip));
  reflash::Surface stage{stage_width, stage_height, reflash::kOpaqueWhite};

  reflash::BackendSW backend;
  backend.beginFrame(stage);
  std::size_t drawn = 0;
  for (const auto& [shape, tag] : shapes) {
    const auto result = reflash::rasterizeShape(shape, raster_options, &diagnostic);
    if (!result) {
      std::fprintf(stderr, "shape %u: %s\n", static_cast<unsigned>(shape.character_id),
                   diagnostic.message.c_str());
      continue;
    }
    const auto texture = backend.createTexture(result->surface);
    if (texture == reflash::kNoTexture) {
      continue;
    }
    reflash::DrawItem item;
    item.texture = texture;
    // DrawItem maps the unit square, so scale it to the raster's pixel size and
    // place it at the shape's position on the stage.
    item.transform =
        reflash::Mat2D::translation(static_cast<float>(shape.bounds.xmin) * pixels_per_twip,
                                    static_cast<float>(shape.bounds.ymin) * pixels_per_twip) *
        reflash::Mat2D::scaling(static_cast<float>(result->surface.width()),
                                static_cast<float>(result->surface.height()));
    backend.drawBatch(std::span<const reflash::DrawItem>{&item, 1});
    std::printf("  shape %u (%s), %dx%d px at (%.1f, %.1f), %zu contour points\n",
                static_cast<unsigned>(shape.character_id),
                std::string{swf::tagName(tag.code)}.c_str(), result->surface.width(),
                result->surface.height(),
                static_cast<double>(item.transform.tx), static_cast<double>(item.transform.ty),
                reflash::flattenShape(shape).pointCount());
    ++drawn;
  }
  backend.endFrame();

  if (!stage.writePPM(options.output)) {
    std::fprintf(stderr, "cannot write %s\n", options.output.c_str());
    return 1;
  }
  std::printf("%s: %dx%d px, %zu shape(s)\n", options.output.c_str(), stage.width(),
              stage.height(), drawn);
  return 0;
}
