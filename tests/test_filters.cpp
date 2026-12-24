// Milestone 8: FILTERLIST parsing, the software filter pipeline, HTML
// EditText formatting, and non-fatal sprite control-tag handling.

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "render/displaylist.h"
#include "render/filter.h"
#include "render/sw/backend_sw.h"
#include "render/text.h"
#include "support/swf_builder.h"
#include "swf/display_tags.h"
#include "swf/filter.h"
#include "swf/reader.h"
#include "swf/text_tags.h"

namespace {

int g_failures = 0;

void check(bool passed, const char* expression, int line) {
  if (!passed) {
    std::fprintf(stderr, "  FAIL (line %d): %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using reflash::BackendSW;
using reflash::ColorTransform;
using reflash::Rgba8;
using reflash::ScratchArena;
using reflash::Surface;
using reflash::test::BitWriter;
using reflash::test::PlaceSpec;

constexpr Rgba8 kOpaqueRed{255, 0, 0, 255};

/// Total alpha of a surface (premultiplied storage, so alpha is the top byte).
long totalAlpha(const Surface& surface) {
  long sum = 0;
  for (int y = 0; y < surface.height(); ++y) {
    const std::uint32_t* row = surface.row(y);
    for (int x = 0; x < surface.width(); ++x) {
      sum += static_cast<long>((row[x] >> 24) & 0xFFu);
    }
  }
  return sum;
}

/// Number of pixels with non-zero alpha.
int opaquePixels(const Surface& surface) {
  int count = 0;
  for (int y = 0; y < surface.height(); ++y) {
    const std::uint32_t* row = surface.row(y);
    for (int x = 0; x < surface.width(); ++x) {
      if (((row[x] >> 24) & 0xFFu) != 0) {
        ++count;
      }
    }
  }
  return count;
}

Surface solidBlock(int width, int height, int x0, int y0, int block, Rgba8 color) {
  Surface surface{width, height, reflash::kTransparent};
  for (int y = y0; y < y0 + block; ++y) {
    for (int x = x0; x < x0 + block; ++x) {
      surface.setPixel(x, y, color);
    }
  }
  return surface;
}

// --- FILTERLIST parsing ----------------------------------------------------

void testFilterListParsing() {
  std::printf("FILTERLIST parsing (all record types)\n");
  const auto shadow = reflash::test::filterDropShadow(swf::Rgba{0, 0, 0, 255}, 4.0f, 4.0f, 45.0f,
                                                      5.0f, 1.0f, 3, false, true);
  const auto blur = reflash::test::filterBlur(2.0f, 3.0f, 2);
  const auto glow = reflash::test::filterGlow(swf::Rgba{255, 0, 0, 128}, 6.0f, 6.0f, 1.5f, 1, true);
  std::array<float, 20> matrix{};
  matrix[0] = 0.5f;
  matrix[19] = 1.0f;
  const auto color_matrix = reflash::test::filterColorMatrix(matrix);
  const auto convolution = reflash::test::filterConvolution(3, 3, 9.0f, 0.0f,
                                                            {1, 1, 1, 1, 1, 1, 1, 1, 1}, true, true);

  // Sizes are the ones the SWF spec fixes, so a wrong layout would desync the
  // following records and fail the field checks below.
  CHECK(shadow.size() == 24);       // id + 23 bytes
  CHECK(blur.size() == 10);         // id + 9 bytes
  CHECK(glow.size() == 16);         // id + 15 bytes
  CHECK(color_matrix.size() == 81); // id + 80 bytes
  CHECK(convolution.size() == 48);  // id + mx + my + divisor + bias + flags + 9 floats

  const auto list = reflash::test::filterList({shadow, blur, glow, color_matrix, convolution});
  std::size_t consumed = 0;
  swf::Diagnostic diagnostic;
  const auto filters = swf::parseFilterList(list, consumed, &diagnostic);
  CHECK(filters.has_value());
  if (!filters) {
    return;
  }
  CHECK(filters->size() == 5);
  CHECK(consumed == list.size());

  const auto& parsed_shadow = (*filters)[0];
  CHECK(parsed_shadow.kind == swf::FilterKind::DropShadow);
  CHECK(parsed_shadow.blur_x == 4.0f);
  CHECK(parsed_shadow.blur_y == 4.0f);
  CHECK(parsed_shadow.angle == 45.0f);
  CHECK(parsed_shadow.distance == 5.0f);
  CHECK(parsed_shadow.strength == 1.0f);
  CHECK(parsed_shadow.passes == 3);
  CHECK(parsed_shadow.knockout);

  const auto& parsed_blur = (*filters)[1];
  CHECK(parsed_blur.kind == swf::FilterKind::Blur);
  CHECK(parsed_blur.blur_x == 2.0f);
  CHECK(parsed_blur.blur_y == 3.0f);
  CHECK(parsed_blur.passes == 2);

  const auto& parsed_glow = (*filters)[2];
  CHECK(parsed_glow.kind == swf::FilterKind::Glow);
  CHECK(parsed_glow.color.a == 128);
  CHECK(parsed_glow.strength == 1.5f);
  CHECK(parsed_glow.inner);

  const auto& parsed_matrix = (*filters)[3];
  CHECK(parsed_matrix.kind == swf::FilterKind::ColorMatrix);
  CHECK(parsed_matrix.color_matrix[0] == 0.5f);
  CHECK(parsed_matrix.color_matrix[19] == 1.0f);

  const auto& parsed_convolution = (*filters)[4];
  CHECK(parsed_convolution.kind == swf::FilterKind::Convolution);
  CHECK(parsed_convolution.matrix_x == 3);
  CHECK(parsed_convolution.matrix_y == 3);
  CHECK(parsed_convolution.divisor == 9.0f);
  CHECK(parsed_convolution.preserve_alpha);
  CHECK(parsed_convolution.clamp_mode);
  CHECK(parsed_convolution.kernel.size() == 9);
}

void testPlaceObject3WithFilters() {
  std::printf("PlaceObject3 FILTERLIST keeps trailing fields aligned\n");
  PlaceSpec spec;
  spec.depth = 1;
  spec.character_id = 7;
  spec.filter_list = reflash::test::filterList({reflash::test::filterBlur(2.0f, 2.0f, 1),
                                                reflash::test::filterGlow(swf::Rgba{0, 0, 255, 255},
                                                                          4.0f, 4.0f, 1.0f)});
  spec.blend_mode = 3;  // multiply, stored *after* the filter list
  spec.visible = true;

  const auto tags = reflash::test::tagPlaceObject3(spec);
  const auto place = swf::parsePlaceObject(swf::TagCode::PlaceObject3, tags, 6, nullptr);
  // parsePlaceObject expects only the payload, so strip the 2-byte header.
  (void)place;

  std::vector<std::uint8_t> payload(tags.begin() + 2, tags.end());
  swf::Diagnostic diagnostic;
  const auto parsed = swf::parsePlaceObject(swf::TagCode::PlaceObject3, payload, 6, &diagnostic);
  CHECK(parsed.has_value());
  if (!parsed) {
    std::fprintf(stderr, "  diagnostic: %s\n", diagnostic.message.c_str());
    return;
  }
  CHECK(parsed->filters.size() == 2);
  CHECK(parsed->filters[0].kind == swf::FilterKind::Blur);
  CHECK(parsed->filters[1].kind == swf::FilterKind::Glow);
  // These live after the filter list: if its length were mis-parsed they would
  // be garbage.
  CHECK(parsed->blend_mode == 3);
  CHECK(parsed->visible);
}

// --- filter passes ---------------------------------------------------------

void testBlurSpreadsAlpha() {
  std::printf("BlurFilter spreads and softens coverage\n");
  ScratchArena arena;
  Surface surface{9, 9, reflash::kTransparent};
  surface.setPixel(4, 4, kOpaqueRed);
  const long before = totalAlpha(surface);
  CHECK(opaquePixels(surface) == 1);

  reflash::blurSurface(surface, 2.0f, 2.0f, 1, arena);
  CHECK(opaquePixels(surface) > 9);
  const std::uint32_t centre = surface.getPremultiplied(4, 4);
  CHECK(((centre >> 24) & 0xFFu) < 255u);
  // A box blur conserves total coverage.
  CHECK(std::abs(totalAlpha(surface) - before) < before / 10);
  CHECK(arena.peakBuffers() >= 1);
}

void testColorMatrixFilter() {
  std::printf("ColorMatrixFilter applies the 4x5 matrix\n");
  Surface surface{2, 1, reflash::kTransparent};
  surface.setPixel(0, 0, kOpaqueRed);
  surface.setPixel(1, 0, kOpaqueRed);

  // Move red into green: out = (0, in.r, 0, in.a).
  std::array<float, 20> matrix{0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                               1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                               0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                               0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
  reflash::colorMatrixSurface(surface, matrix);
  const Rgba8 pixel = surface.getPixel(0, 0);
  CHECK(pixel.r == 0);
  CHECK(pixel.g == 255);
  CHECK(pixel.b == 0);
  CHECK(pixel.a == 255);

  // Half-intensity red.
  std::array<float, 20> dim{0.5f, 0.0f, 0.0f, 0.0f, 0.0f,
                            0.0f, 0.5f, 0.0f, 0.0f, 0.0f,
                            0.0f, 0.0f, 0.5f, 0.0f, 0.0f,
                            0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
  reflash::colorMatrixSurface(surface, dim);
  const Rgba8 dimmed = surface.getPixel(0, 0);
  CHECK(dimmed.g >= 126 && dimmed.g <= 129);
}

void testConvolutionFilter() {
  std::printf("ConvolutionFilter identity and averaging kernels\n");
  ScratchArena arena;
  Surface surface{5, 5, reflash::kTransparent};
  for (int y = 1; y < 4; ++y) {
    for (int x = 1; x < 4; ++x) {
      surface.setPixel(x, y, Rgba8{200, 100, 50, 255});
    }
  }
  const Surface original = surface;

  swf::Filter identity;
  identity.kind = swf::FilterKind::Convolution;
  identity.matrix_x = 3;
  identity.matrix_y = 3;
  identity.divisor = 1.0f;
  identity.kernel = {0, 0, 0, 0, 1, 0, 0, 0, 0};
  reflash::convolveSurface(surface, identity, arena);
  for (int y = 0; y < surface.height(); ++y) {
    for (int x = 0; x < surface.width(); ++x) {
      CHECK(surface.getPixel(x, y) == original.getPixel(x, y));
    }
  }

  // A 3x3 box average must bleed colour into the previously empty corner.
  swf::Filter box = identity;
  box.preserve_alpha = false;
  box.divisor = 9.0f;
  box.kernel = {1, 1, 1, 1, 1, 1, 1, 1, 1};
  reflash::convolveSurface(surface, box, arena);
  const Rgba8 corner = surface.getPixel(0, 0);
  CHECK(corner.a > 0);
  CHECK(corner.a < 255);
  // The centre stays close to the original colour.
  const Rgba8 centre = surface.getPixel(2, 2);
  CHECK(std::abs(static_cast<int>(centre.r) - 200) < 12);
}

void testDropShadowFilter() {
  std::printf("DropShadowFilter draws a blurred copy behind the source\n");
  ScratchArena arena;
  Surface surface = solidBlock(24, 16, 2, 2, 6, kOpaqueRed);

  swf::Filter shadow;
  shadow.kind = swf::FilterKind::DropShadow;
  shadow.color = swf::Rgba{0, 0, 0, 255};
  shadow.blur_x = 0.0f;
  shadow.blur_y = 0.0f;
  shadow.angle = 0.0f;      // +x
  shadow.distance = 6.0f;
  shadow.strength = 1.0f;
  shadow.passes = 1;
  reflash::dropShadowSurface(surface, shadow, arena);

  // The source block keeps its colour...
  CHECK(surface.getPixel(3, 3) == kOpaqueRed);
  // ...and the shadow appears to its right, with no red.
  const Rgba8 behind = surface.getPixel(10, 3);
  CHECK(behind.a == 255);
  CHECK(behind.r == 0);
  CHECK(behind.g == 0);
  // Nothing leaks left of the block.
  CHECK(surface.getPixel(0, 3).a == 0);
}

void testGlowFilter() {
  std::printf("GlowFilter adds a tinted halo around the source\n");
  ScratchArena arena;
  Surface surface = solidBlock(21, 21, 8, 8, 5, kOpaqueRed);

  swf::Filter glow;
  glow.kind = swf::FilterKind::Glow;
  glow.color = swf::Rgba{0, 0, 255, 255};
  glow.blur_x = 3.0f;
  glow.blur_y = 3.0f;
  glow.strength = 1.0f;
  glow.passes = 2;
  reflash::glowSurface(surface, glow, arena);

  // The object itself is untouched.
  CHECK(surface.getPixel(10, 10) == kOpaqueRed);
  // A pixel just outside the block picked up blue halo coverage.
  const Rgba8 halo = surface.getPixel(7, 10);
  CHECK(halo.a > 0);
  CHECK(halo.b > halo.r);
}

void testScratchArenaReuse() {
  std::printf("ScratchArena reuses buffers across leases\n");
  ScratchArena arena;
  {
    auto first = arena.acquire(32, 32);
    auto second = arena.acquire(32, 32);
    CHECK(arena.inUse() == 2);
    CHECK(arena.peakBuffers() == 2);
    CHECK(first.get() != second.get());
  }
  CHECK(arena.inUse() == 0);
  const std::size_t buffers = arena.bufferCount();
  {
    auto again = arena.acquire(32, 32);
    CHECK(arena.inUse() == 1);
    CHECK(arena.bufferCount() == buffers);
  }
  arena.reset();
  CHECK(arena.inUse() == 0);
}

// --- HTML text -------------------------------------------------------------

void testHtmlParsingAndRendering() {
  std::printf("HTML EditText parses markup into formatted runs\n");
  const std::string markup =
      "<p align=\"center\"><font color=\"#999999\" size=\"12\">HI &amp; "
      "&lt;BYE&gt;</font><br><b>BOLD</b><i>ital</i></p>";
  const auto runs = reflash::parseHtmlText(markup, Rgba8{0, 0, 0, 255});
  CHECK(!runs.empty());
  std::string plain;
  bool saw_bold = false;
  bool saw_italic = false;
  bool saw_break = false;
  bool saw_center = false;
  bool saw_grey = false;
  bool saw_size = false;
  for (const auto& run : runs) {
    plain += run.text;
    saw_bold = saw_bold || run.bold;
    saw_italic = saw_italic || run.italic;
    saw_break = saw_break || run.line_break;
    saw_center = saw_center || run.align == reflash::HtmlAlign::Center;
    saw_grey = saw_grey || (run.color.r == 153 && run.color.g == 153 && run.color.b == 153);
    saw_size = saw_size || run.size_px == 12.0f;
  }
  // No markup survives, but decoded entities legitimately contain '<'/'>'.
  CHECK(plain.find("<p") == std::string::npos);
  CHECK(plain.find("<font") == std::string::npos);
  CHECK(plain.find("HI & <BYE>") != std::string::npos);
  CHECK(saw_bold);
  CHECK(saw_italic);
  CHECK(saw_break);
  CHECK(saw_center);
  CHECK(saw_grey);
  CHECK(saw_size);

  // Unknown tags are dropped, an unknown entity and an unterminated '<' are
  // kept as literal text.
  const auto odd =
      reflash::parseHtmlText("<span>x</span> &unknown; 2 <", Rgba8{0, 0, 0, 255});
  std::string odd_text;
  for (const auto& run : odd) {
    odd_text += run.text;
  }
  CHECK(odd_text.find("&unknown;") != std::string::npos);
  CHECK(odd_text.find("2 <") != std::string::npos);

  // Rendering: the HTML field paints grey glyphs, never the markup itself.
  swf::EditTextDefinition edit;
  edit.bounds = swf::Rect{0, 3000, 0, 600};  // 150x30 px
  edit.html = true;
  edit.multiline = true;
  edit.font_height = 240;
  edit.text_color = swf::Rgba{0, 0, 0, 255};
  reflash::TextRenderOptions options;
  options.scale = 1.0f;
  options.force_builtin_device_font = true;
  const auto rendered = reflash::renderEditText(edit, markup, reflash::FontLookup{}, options);
  CHECK(rendered.has_value());
  if (!rendered) {
    return;
  }
  int grey_ink = 0;
  int dark_ink = 0;
  for (int y = 0; y < rendered->surface.height(); ++y) {
    for (int x = 0; x < rendered->surface.width(); ++x) {
      const Rgba8 pixel = rendered->surface.getPixel(x, y);
      if (pixel.a < 128) {
        continue;
      }
      if (pixel.r > 120 && pixel.r < 190 && pixel.g == pixel.r && pixel.b == pixel.r) {
        ++grey_ink;
      } else if (pixel.r < 40 && pixel.g < 40 && pixel.b < 40) {
        ++dark_ink;
      }
    }
  }
  // The <font color> run dominates; the uncoloured <b>/<i> runs are dark.
  CHECK(grey_ink > 20);
  CHECK(dark_ink > 0);

  // A non-HTML field with the same text keeps the markup verbatim: no grey.
  edit.html = false;
  const auto literal = reflash::renderEditText(edit, markup, reflash::FontLookup{}, options);
  CHECK(literal.has_value());
  if (literal) {
    int grey = 0;
    for (int y = 0; y < literal->surface.height(); ++y) {
      for (int x = 0; x < literal->surface.width(); ++x) {
        const Rgba8 pixel = literal->surface.getPixel(x, y);
        if (pixel.a > 128 && pixel.r > 120 && pixel.r < 190 && pixel.g == pixel.r) {
          ++grey;
        }
      }
    }
    CHECK(grey == 0);
  }
}

// --- non-fatal sprite parsing ---------------------------------------------

void testBrokenControlTagKeepsSprite() {
  std::printf("A broken control tag is skipped, not fatal for the sprite\n");
  std::vector<std::uint8_t> control;
  // A PlaceObject2 whose payload claims a character but stops before the depth.
  const std::vector<std::uint8_t> broken{0x02u, 0x01u};
  reflash::test::appendTag(control, swf::TagCode::PlaceObject2, broken);
  PlaceSpec good_spec;
  good_spec.depth = 1;
  good_spec.character_id = 42;
  const auto good = reflash::test::tagPlaceObject2(good_spec);
  control.insert(control.end(), good.begin(), good.end());
  const auto show = reflash::test::tagShowFrame();
  control.insert(control.end(), show.begin(), show.end());

  const auto sprite_tags = reflash::test::tagDefineSprite(9, 1, control);
  std::vector<std::uint8_t> payload(sprite_tags.begin() + 2, sprite_tags.end());
  swf::Diagnostic diagnostic;
  const auto sprite = swf::parseDefineSprite(payload, 6, &diagnostic);
  CHECK(sprite.has_value());
  if (!sprite) {
    std::fprintf(stderr, "  diagnostic: %s\n", diagnostic.message.c_str());
    return;
  }
  CHECK(sprite->sprite_id == 9);
  CHECK(sprite->frames.size() == 1);
  CHECK(sprite->frames[0].ops.size() == 1);
  if (!sprite->frames[0].ops.empty()) {
    CHECK(sprite->frames[0].ops[0].place.character_id == 42);
  }
}

// --- stage integration -----------------------------------------------------

void testStageRendersFilteredSprite() {
  std::printf("Stage applies filters when a placed object carries them\n");
  std::vector<std::uint8_t> tags;
  const auto shape = reflash::test::tagDefineShapeRect(
      5, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{255, 0, 0, 255});
  tags.insert(tags.end(), shape.begin(), shape.end());

  PlaceSpec spec;
  spec.depth = 1;
  spec.character_id = 5;
  spec.matrix = swf::Matrix{1.0f, 1.0f, 0.0f, 0.0f, 2000, 2000};
  spec.filter_list = reflash::test::filterList({reflash::test::filterBlur(2.0f, 2.0f, 1)});
  const auto place = reflash::test::tagPlaceObject3(spec);
  tags.insert(tags.end(), place.begin(), place.end());
  const auto show = reflash::test::tagShowFrame();
  tags.insert(tags.end(), show.begin(), show.end());

  const auto bytes = reflash::test::buildMovie(swf::Rect{0, 4000, 0, 4000}, 12.0f, 1, tags);
  const auto reader = swf::Reader::open(bytes);
  CHECK(reader.has_value());
  if (!reader) {
    return;
  }
  const auto movie = reflash::buildMovieDefinition(*reader);
  CHECK(movie.has_value());
  if (!movie) {
    return;
  }
  CHECK(movie->skipped_characters.empty());
  CHECK(movie->frames.size() == 1);
  CHECK(movie->frames[0].ops.size() == 1);
  CHECK(movie->frames[0].ops[0].place.filters.size() == 1);

  reflash::Stage stage{*movie};
  BackendSW backend;
  stage.render(backend);
  CHECK(stage.filteredObjects() == 1);
  // The shape covers 100x100 px at (100, 100); after the blur its edge pixels
  // are partially covered, so the exact interior is still red but the corner is
  // no longer fully transparent.
  const Rgba8 interior = stage.surface().getPixel(150, 150);
  CHECK(interior.r == 255);
  CHECK(interior.a == 255);
  // The stage background is opaque white, so blur shows up as a colour ramp
  // towards the shape's edge rather than as partial alpha.
  const Rgba8 far = stage.surface().getPixel(60, 150);
  CHECK(far.r == 255 && far.g == 255 && far.b == 255);
  const Rgba8 edge = stage.surface().getPixel(99, 150);
  CHECK(edge.r == 255);
  CHECK(edge.g > 0);
  CHECK(edge.g < 255);

  // A second render must not leak buffers or textures.
  stage.render(backend);
  CHECK(stage.filteredObjects() == 1);
  CHECK(stage.scratch().inUse() == 0);
}

void testFilterSurfaceIsCroppedToBounds() {
  std::printf("Filtered objects use a surface sized to their bounds, not the stage\n");
  std::vector<std::uint8_t> tags;
  const auto shape = reflash::test::tagDefineShapeRect(
      5, swf::Rect{0, 2000, 0, 2000}, swf::Rgba{255, 0, 0, 255});
  tags.insert(tags.end(), shape.begin(), shape.end());

  PlaceSpec spec;
  spec.depth = 1;
  spec.character_id = 5;
  spec.matrix = swf::Matrix{1.0f, 1.0f, 0.0f, 0.0f, 2000, 2000};
  spec.filter_list = reflash::test::filterList({reflash::test::filterBlur(2.0f, 2.0f, 1)});
  const auto place = reflash::test::tagPlaceObject3(spec);
  tags.insert(tags.end(), place.begin(), place.end());
  const auto show = reflash::test::tagShowFrame();
  tags.insert(tags.end(), show.begin(), show.end());

  // A 1000x1000 px stage holding one 100x100 px filtered shape at (100, 100).
  const auto bytes = reflash::test::buildMovie(swf::Rect{0, 20000, 0, 20000}, 12.0f, 1, tags);
  const auto reader = swf::Reader::open(bytes);
  CHECK(reader.has_value());
  if (!reader) {
    return;
  }
  const auto movie = reflash::buildMovieDefinition(*reader);
  CHECK(movie.has_value());
  if (!movie) {
    return;
  }

  reflash::Stage stage{*movie};
  BackendSW backend;
  stage.render(backend);
  CHECK(stage.filteredObjects() == 1);
  // Blur 2 with one pass spreads ~6 px each way, so the offscreen surface stays
  // near 112x112 instead of the 1000x1000 stage.
  const int surface_pixels = stage.largestFilterSurface();
  CHECK(surface_pixels > 0);
  CHECK(surface_pixels < 200 * 200);
  // The filtered result still lands where the shape was placed.
  const Rgba8 interior = stage.surface().getPixel(150, 150);
  CHECK(interior.r == 255);
  CHECK(interior.a == 255);
}

}  // namespace

int main() {
  testFilterListParsing();
  testPlaceObject3WithFilters();
  testBlurSpreadsAlpha();
  testColorMatrixFilter();
  testConvolutionFilter();
  testDropShadowFilter();
  testGlowFilter();
  testScratchArenaReuse();
  testHtmlParsingAndRendering();
  testBrokenControlTagKeepsSprite();
  testStageRendersFilteredSprite();
  testFilterSurfaceIsCroppedToBounds();

  if (g_failures == 0) {
    std::printf("all filter tests passed\n");
    return 0;
  }
  std::fprintf(stderr, "%d filter test(s) failed\n", g_failures);
  return 1;
}
