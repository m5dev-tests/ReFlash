#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "render/backend.h"
#include "render/rasterizer.h"
#include "render/surface.h"
#include "render/sw/backend_sw.h"
#include "swf/shape.h"
#include "swf/types.h"

namespace {

int g_failures = 0;

void check(bool passed, const char* expression, int line) {
  if (!passed) {
    std::fprintf(stderr, "  FAIL (line %d): %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

constexpr reflash::Rgba8 kRed{255, 0, 0, 255};
constexpr reflash::Rgba8 kGreen{0, 255, 0, 255};
constexpr reflash::Rgba8 kBlue{0, 0, 255, 255};

bool near(std::uint8_t value, int expected, int tolerance) {
  return std::abs(static_cast<int>(value) - expected) <= tolerance;
}

std::size_t opaquePixels(const reflash::Surface& surface) {
  std::size_t count = 0;
  for (const auto pixel : surface.pixels()) {
    if ((pixel >> 24) == 255u) {
      ++count;
    }
  }
  return count;
}

std::size_t visiblePixels(const reflash::Surface& surface) {
  std::size_t count = 0;
  for (const auto pixel : surface.pixels()) {
    if ((pixel >> 24) != 0u) {
      ++count;
    }
  }
  return count;
}

// --- shape builders --------------------------------------------------------

swf::Shape makeShape(swf::Rect bounds) {
  swf::Shape shape;
  shape.version = swf::ShapeVersion::V3;
  shape.character_id = 1;
  shape.bounds = bounds;
  return shape;
}

void addSolidFill(swf::Shape& shape, reflash::Rgba8 color) {
  swf::FillStyle style;
  style.type = swf::FillType::Solid;
  style.color = swf::Rgba{color.r, color.g, color.b, color.a};
  shape.fill_styles.push_back(style);
}

void addGradientFill(swf::Shape& shape, swf::FillType type, float scale_x, float scale_y, int tx,
                     int ty, swf::Rgba from, swf::Rgba to) {
  swf::FillStyle style;
  style.type = type;
  style.gradient_matrix.scale_x = scale_x;
  style.gradient_matrix.scale_y = scale_y;
  style.gradient_matrix.translate_x = tx;
  style.gradient_matrix.translate_y = ty;
  style.gradient.spread = swf::GradientSpread::Pad;
  style.gradient.records.push_back(swf::GradientRecord{0, from});
  style.gradient.records.push_back(swf::GradientRecord{255, to});
  shape.fill_styles.push_back(style);
}

void addLineStyle(swf::Shape& shape, std::uint16_t width, reflash::Rgba8 color) {
  swf::LineStyle style;
  style.width = width;
  style.color = swf::Rgba{color.r, color.g, color.b, color.a};
  shape.line_styles.push_back(style);
}

/// Style change with a move; pass -1 to leave a style slot untouched.
swf::StyleChangeRecord moveTo(int x, int y, int fill0, int line) {
  swf::StyleChangeRecord change;
  change.has_move_to = true;
  change.move_x = x;
  change.move_y = y;
  if (fill0 >= 0) {
    change.has_fill0 = true;
    change.fill0 = static_cast<std::uint16_t>(fill0);
  }
  if (line >= 0) {
    change.has_line = true;
    change.line = static_cast<std::uint16_t>(line);
  }
  return change;
}

/// Move that selects a fillStyle1 (the dual-sided partner of fillStyle0).
swf::StyleChangeRecord moveToFill1(int x, int y, int fill0, int fill1) {
  auto change = moveTo(x, y, fill0, -1);
  if (fill1 >= 0) {
    change.has_fill1 = true;
    change.fill1 = static_cast<std::uint16_t>(fill1);
  }
  return change;
}

swf::StraightEdgeRecord edge(int dx, int dy) {
  swf::StraightEdgeRecord record;
  record.dx = dx;
  record.dy = dy;
  return record;
}

swf::CurvedEdgeRecord curve(int control_dx, int control_dy, int anchor_dx, int anchor_dy) {
  swf::CurvedEdgeRecord record;
  record.control_dx = control_dx;
  record.control_dy = control_dy;
  record.anchor_dx = anchor_dx;
  record.anchor_dy = anchor_dy;
  return record;
}

void addStraightRect(swf::Shape& shape, int x0, int y0, int x1, int y1, int fill0 = 1) {
  shape.records.emplace_back(moveTo(x0, y0, fill0, -1));
  shape.records.emplace_back(edge(x1 - x0, 0));
  shape.records.emplace_back(edge(0, y1 - y0));
  shape.records.emplace_back(edge(x0 - x1, 0));
  shape.records.emplace_back(edge(0, y0 - y1));
}

/// Same rectangle traced the other way round, which is how SWF shapes punch
/// holes under the non-zero winding rule.
void addStraightRectReversed(swf::Shape& shape, int x0, int y0, int x1, int y1,
                             int fill0 = 1) {
  shape.records.emplace_back(moveTo(x0, y0, fill0, -1));
  shape.records.emplace_back(edge(0, y1 - y0));
  shape.records.emplace_back(edge(x1 - x0, 0));
  shape.records.emplace_back(edge(0, y0 - y1));
  shape.records.emplace_back(edge(x0 - x1, 0));
}

reflash::RasterResult raster(const swf::Shape& shape, reflash::RasterOptions options = {}) {
  const auto result = reflash::rasterizeShape(shape, options);
  CHECK(result.has_value());
  return result.value_or(reflash::RasterResult{});
}

// --- tests -----------------------------------------------------------------

void testSurfaceBasics() {
  reflash::Surface surface{4, 3};
  CHECK(surface.width() == 4);
  CHECK(surface.height() == 3);
  CHECK(surface.stride() == 4);
  CHECK(surface.pixelCount() == 12);
  CHECK(!surface.empty());

  surface.clear(kRed);
  CHECK(surface.getPixel(0, 0) == kRed);
  CHECK(surface.getPixel(3, 2) == kRed);
  CHECK(opaquePixels(surface) == 12);

  // Odd dimensions exercise the 64-bit fill tail.
  reflash::Surface odd{3, 3, kBlue};
  CHECK(odd.getPixel(2, 2) == kBlue);
  CHECK(opaquePixels(odd) == 9);

  surface.setPixel(1, 1, kGreen);
  CHECK(surface.getPixel(1, 1) == kGreen);
  CHECK(surface.getPixel(1, 0) == kRed);

  // Out of bounds is a no-op / transparent, never a crash.
  surface.setPixel(-1, 0, kGreen);
  surface.setPixel(4, 0, kGreen);
  surface.setPixel(0, 3, kGreen);
  CHECK(surface.getPixel(-5, -5) == reflash::kTransparent);
  CHECK(surface.getPixel(99, 99) == reflash::kTransparent);
  surface.blendPixel(-1, -1, kGreen);

  // Half-transparent white over opaque black: premultiplied 128 in every channel.
  reflash::Surface over{2, 2, reflash::kOpaqueBlack};
  over.blendPixel(0, 0, reflash::Rgba8{255, 255, 255, 128});
  const reflash::Rgba8 blended = over.getPixel(0, 0);
  CHECK(blended.a == 128);
  CHECK(blended.r == 255 && blended.g == 255 && blended.b == 255);

  // Premultiplied round trip stays within one unit.
  reflash::Surface translucent{1, 1};
  translucent.clear(reflash::Rgba8{100, 150, 200, 128});
  const reflash::Rgba8 back = translucent.getPixel(0, 0);
  CHECK(back.a == 128);
  CHECK(near(back.r, 100, 1));
  CHECK(near(back.g, 150, 1));
  CHECK(near(back.b, 200, 1));

  CHECK(reflash::Surface::premultiply(reflash::Rgba8{10, 20, 30, 0}) == 0u);
  CHECK(reflash::Surface::premultiply(kRed) == 0xFF0000FFu);
  CHECK(reflash::Surface::unpremultiply(0xFF0000FFu) == kRed);
}

void testPpmRoundTrip() {
  reflash::Surface surface{8, 4};
  for (int y = 0; y < surface.height(); ++y) {
    for (int x = 0; x < surface.width(); ++x) {
      surface.setPixel(x, y, reflash::Rgba8{static_cast<std::uint8_t>(x * 30),
                                            static_cast<std::uint8_t>(y * 60), 200, 255});
    }
  }

  const auto path = std::filesystem::temp_directory_path() / "reflash_surface_roundtrip.ppm";
  CHECK(surface.writePPM(path));

  const auto loaded = reflash::readPPM(path);
  CHECK(loaded.has_value());
  if (loaded) {
    CHECK(loaded->width() == surface.width());
    CHECK(loaded->height() == surface.height());
    bool identical = true;
    for (int y = 0; y < surface.height(); ++y) {
      for (int x = 0; x < surface.width(); ++x) {
        const auto expected = surface.getPixel(x, y);
        const auto actual = loaded->getPixel(x, y);
        if (expected.r != actual.r || expected.g != actual.g || expected.b != actual.b ||
            actual.a != 255) {
          identical = false;
        }
      }
    }
    CHECK(identical);
  }
  std::filesystem::remove(path);

  CHECK(!reflash::readPPM(std::filesystem::temp_directory_path() / "reflash_missing.ppm"));
}

void testSolidRectangle() {
  auto shape = makeShape(swf::Rect{0, 2000, 0, 1000});  // 100 x 50 px at 1:1
  addSolidFill(shape, kRed);
  addStraightRect(shape, 0, 0, 2000, 1000);

  const auto result = raster(shape);
  CHECK(result.surface.width() == 100);
  CHECK(result.surface.height() == 50);
  CHECK(result.bounds == (swf::Rect{0, 2000, 0, 1000}));

  CHECK(result.surface.getPixel(50, 25) == kRed);
  CHECK(result.surface.getPixel(0, 0) == kRed);
  CHECK(result.surface.getPixel(99, 49) == kRed);
  // The rectangle aligns exactly with pixel edges, so coverage is complete.
  CHECK(opaquePixels(result.surface) == 100u * 50u);

  // Transform helper agrees with the pixel mapping.
  const auto centre = result.shape_to_surface.apply(reflash::Vec2{1000.0f, 500.0f});
  CHECK(near(static_cast<std::uint8_t>(centre.x), 50, 0));
  CHECK(near(static_cast<std::uint8_t>(centre.y), 25, 0));
}

void testSolidTriangle() {
  auto shape = makeShape(swf::Rect{0, 1000, 0, 1000});  // 50 x 50 px
  addSolidFill(shape, kGreen);
  shape.records.emplace_back(moveTo(0, 0, 1, -1));
  shape.records.emplace_back(edge(1000, 0));
  shape.records.emplace_back(edge(-1000, 1000));
  shape.records.emplace_back(edge(0, -1000));

  const auto result = raster(shape);
  CHECK(result.surface.width() == 50);
  CHECK(result.surface.height() == 50);

  CHECK(result.surface.getPixel(2, 2) == kGreen);   // well inside
  CHECK(result.surface.getPixel(40, 5) == kGreen);  // x + y = 45 < 50
  CHECK(result.surface.getPixel(5, 40) == kGreen);
  CHECK(result.surface.getPixel(45, 45).a == 0);  // x + y = 90 > 50
  CHECK(result.surface.getPixel(49, 49).a == 0);

  // Roughly half of the bounding box is covered.
  const std::size_t covered = visiblePixels(result.surface);
  CHECK(covered > 1100 && covered < 1400);
}

void testCurvedCircle() {
  auto shape = makeShape(swf::Rect{0, 1000, 0, 1000});  // 50 x 50 px, radius 500 twips
  addSolidFill(shape, kBlue);
  shape.records.emplace_back(moveTo(1000, 500, 1, -1));
  shape.records.emplace_back(curve(0, 500, -500, 0));
  shape.records.emplace_back(curve(-500, 0, 0, -500));
  shape.records.emplace_back(curve(0, -500, 500, 0));
  shape.records.emplace_back(curve(500, 0, 0, 500));

  const auto flattened = reflash::flattenShape(shape);
  CHECK(flattened.fills.size() == 1);
  if (flattened.fills.size() == 1) {
    CHECK(flattened.fills[0].subpaths.size() == 1);
    if (flattened.fills[0].subpaths.size() == 1) {
      // Four quadratic quarters flatten to considerably more than four points.
      CHECK(flattened.fills[0].subpaths[0].points.size() > 16);
    }
  }

  const auto result = raster(shape);
  CHECK(result.surface.getPixel(25, 25) == kBlue);  // centre
  CHECK(result.surface.getPixel(25, 1) == kBlue);   // top, inside the radius
  CHECK(result.surface.getPixel(1, 1).a == 0);      // corner, outside
  CHECK(result.surface.getPixel(48, 48).a == 0);

  const double area = static_cast<double>(visiblePixels(result.surface));
  const double expected = 3.14159265 * 25.0 * 25.0;  // ~1963 px
  CHECK(area > expected * 0.93 && area < expected * 1.12);
}

void testFillRules() {
  // Even-odd is the SWF default (Ruffle: FillRule::from_flags), so a contour
  // nested inside another is a hole no matter how it is wound.
  auto even_odd = makeShape(swf::Rect{0, 2000, 0, 2000});  // 100 x 100 px
  addSolidFill(even_odd, kRed);
  addStraightRect(even_odd, 0, 0, 2000, 2000);
  addStraightRect(even_odd, 500, 500, 1500, 1500);
  const auto even_odd_result = raster(even_odd);
  CHECK(even_odd_result.surface.getPixel(50, 50).a == 0);
  CHECK(even_odd_result.surface.getPixel(10, 10) == kRed);
  const double even_odd_area = static_cast<double>(visiblePixels(even_odd_result.surface));
  CHECK(even_odd_area > 7000.0 && even_odd_area < 8100.0);  // 10000 - 2500

  // DefineShape4 with UsesFillWindingRule fills non-zero: a contour wound the
  // same way as the outer one stays filled.
  auto non_zero = makeShape(swf::Rect{0, 2000, 0, 2000});
  non_zero.uses_fill_winding_rule = true;
  addSolidFill(non_zero, kRed);
  addStraightRect(non_zero, 0, 0, 2000, 2000);
  addStraightRect(non_zero, 500, 500, 1500, 1500);
  const auto non_zero_result = raster(non_zero);
  CHECK(non_zero_result.surface.getPixel(50, 50) == kRed);
  CHECK(visiblePixels(non_zero_result.surface) > 9900);

  // A contour wound against the outer one is a hole under either rule.
  auto holed = makeShape(swf::Rect{0, 2000, 0, 2000});
  addSolidFill(holed, kRed);
  addStraightRect(holed, 0, 0, 2000, 2000);
  addStraightRectReversed(holed, 500, 500, 1500, 1500);
  const auto flattened = reflash::flattenShape(holed);
  CHECK(flattened.fills.size() == 1);
  if (flattened.fills.size() == 1) {
    CHECK(flattened.fills[0].subpaths.size() == 2);
    CHECK(flattened.fills[0].even_odd);
  }

  const auto result = raster(holed);
  CHECK(result.surface.getPixel(50, 50).a == 0);  // hole interior is empty
  CHECK(result.surface.getPixel(10, 50) == kRed);
  CHECK(result.surface.getPixel(50, 10) == kRed);
  CHECK(result.surface.getPixel(90, 90) == kRed);

  const std::size_t covered = visiblePixels(result.surface);
  // 100x100 outer minus the 50x50 hole.
  CHECK(covered > 7000 && covered < 8100);
}

void testFillStyle0EdgesAreReversed() {
  // Flash fill paths are dual sided: fillStyle1 keeps the recorded direction and
  // fillStyle0 is the same outline traversed the other way (Ruffle flushes
  // fillStyle0 with `flip = true`). Without the flip, holes authoring with
  // fillStyle0 come out solid and thin strokes get erased.
  auto shape = makeShape(swf::Rect{0, 1000, 0, 1000});
  addSolidFill(shape, kRed);
  addSolidFill(shape, kBlue);
  shape.records.emplace_back(moveToFill1(0, 0, -1, 2));  // fillStyle1 = 2
  shape.records.emplace_back(edge(1000, 0));
  shape.records.emplace_back(edge(0, 1000));
  // fillStyle1 is switched off so this run belongs to fillStyle0 alone.
  shape.records.emplace_back(moveToFill1(0, 0, 1, 0));
  shape.records.emplace_back(edge(1000, 0));
  shape.records.emplace_back(edge(0, 1000));

  const auto flattened = reflash::flattenShape(shape);
  CHECK(flattened.fills.size() == 2);
  if (flattened.fills.size() == 2) {
    const auto& from_fill0 = flattened.fills[0];  // style 1 == fillStyle0
    const auto& from_fill1 = flattened.fills[1];  // style 2 == fillStyle1
    CHECK(from_fill1.style_index == 2);
    CHECK(from_fill0.style_index == 1);
    CHECK(from_fill0.subpaths.size() == 1);
    CHECK(from_fill1.subpaths.size() == 1);
    if (from_fill0.subpaths.size() == 1 && from_fill1.subpaths.size() == 1) {
      const auto& fill0_points = from_fill0.subpaths[0].points;
      const auto& fill1_points = from_fill1.subpaths[0].points;
      CHECK(fill0_points.size() == fill1_points.size());
      // fillStyle1 keeps the recorded order ...
      CHECK(fill1_points.front().x == 0.0f);
      CHECK(fill1_points.front().y == 0.0f);
      // ... and fillStyle0 is the same outline traversed backwards.
      CHECK(fill0_points.front().x == fill1_points.back().x);
      CHECK(fill0_points.front().y == fill1_points.back().y);
      CHECK(fill0_points.back().x == fill1_points.front().x);
      CHECK(fill0_points.back().y == fill1_points.front().y);
    }
  }
}

void testContourSegmentsAreStitched() {
  // A contour can be interrupted by a style change and resumed later; the edges
  // of one fill style are an "edge soup" that has to be linked by endpoint.
  auto shape = makeShape(swf::Rect{0, 1000, 0, 1000});
  addSolidFill(shape, kRed);
  shape.records.emplace_back(moveToFill1(0, 0, -1, 1));
  shape.records.emplace_back(edge(1000, 0));  // A -> B
  shape.records.emplace_back(edge(0, 1000));  // B -> C
  // Pen lifts, then the same fill continues from C back to A.
  shape.records.emplace_back(moveToFill1(1000, 1000, -1, 1));
  shape.records.emplace_back(edge(-1000, 0));  // C -> D
  shape.records.emplace_back(edge(0, -1000));  // D -> A

  const auto flattened = reflash::flattenShape(shape);
  CHECK(flattened.fills.size() == 1);
  if (flattened.fills.size() == 1) {
    CHECK(flattened.fills[0].subpaths.size() == 1);
    if (flattened.fills[0].subpaths.size() == 1) {
      const auto& subpath = flattened.fills[0].subpaths[0];
      CHECK(subpath.points.size() == 5);  // A B C D A
      CHECK(subpath.closed);
    }
  }

  const auto result = raster(shape);
  CHECK(result.surface.getPixel(25, 25) == kRed);
  const std::size_t covered = visiblePixels(result.surface);
  CHECK(covered > 2400 && covered < 2600);
}

void testOpenStrokeIsNotClosed() {
  // Strokes are undirected: an open run must not gain a closing edge (a stray
  // line across the glyph).
  auto shape = makeShape(swf::Rect{0, 2000, 0, 2000});
  swf::LineStyle line;
  line.width = 40;
  shape.line_styles.push_back(line);
  shape.records.emplace_back(moveTo(0, 0, -1, 1));
  shape.records.emplace_back(edge(1000, 0));
  shape.records.emplace_back(edge(0, 1000));

  const auto flattened = reflash::flattenShape(shape);
  CHECK(flattened.strokes.size() == 1);
  if (flattened.strokes.size() == 1) {
    CHECK(flattened.strokes[0].subpaths.size() == 1);
    if (flattened.strokes[0].subpaths.size() == 1) {
      CHECK(!flattened.strokes[0].subpaths[0].closed);
      CHECK(flattened.strokes[0].subpaths[0].points.size() == 3);
    }
  }
}

void testCurveToleranceScalesWithZoom() {
  // lyon's fill tolerance is 0.1 px, so zooming in has to subdivide further;
  // a fixed twip tolerance breaks expensive rounded artwork at large scales.
  auto shape = makeShape(swf::Rect{0, 1000, 0, 1000});
  addSolidFill(shape, kRed);
  shape.records.emplace_back(moveTo(1000, 500, 1, -1));
  shape.records.emplace_back(curve(0, 500, -500, 0));
  shape.records.emplace_back(curve(-500, 0, 0, -500));
  shape.records.emplace_back(curve(0, -500, 500, 0));
  shape.records.emplace_back(curve(500, 0, 0, 500));

  const auto coarse = reflash::flattenShape(shape, 4.0f);
  const auto fine = reflash::flattenShape(shape, 0.25f);
  CHECK(coarse.fills.size() == 1);
  CHECK(fine.fills.size() == 1);
  if (coarse.fills.size() == 1 && fine.fills.size() == 1) {
    CHECK(fine.fills[0].subpaths[0].points.size() >
          coarse.fills[0].subpaths[0].points.size());
  }
}

void testLinearGradient() {
  auto shape = makeShape(swf::Rect{0, 2000, 0, 200});  // 100 x 10 px
  // Gradient space spans +-16384 twips, so this maps x=0..2000 to -1..+1.
  addGradientFill(shape, swf::FillType::LinearGradient, 16.384f, 16.384f, -16384, -16384,
                  swf::Rgba{255, 0, 0, 255}, swf::Rgba{0, 0, 255, 255});
  addStraightRect(shape, 0, 0, 2000, 200);

  const auto result = raster(shape);
  CHECK(result.surface.width() == 100);
  CHECK(result.surface.height() == 10);

  const auto left = result.surface.getPixel(0, 5);
  const auto middle = result.surface.getPixel(50, 5);
  const auto right = result.surface.getPixel(99, 5);

  CHECK(left.r >= 250 && left.b <= 5);
  CHECK(right.b >= 250 && right.r <= 5);
  CHECK(near(middle.r, 127, 8));
  CHECK(near(middle.b, 127, 8));
  CHECK(middle.a == 255);

  // Monotonic left-to-right interpolation.
  bool monotonic = true;
  for (int x = 1; x < result.surface.width(); ++x) {
    const auto previous = result.surface.getPixel(x - 1, 5);
    const auto current = result.surface.getPixel(x, 5);
    if (current.r > previous.r || current.b < previous.b) {
      monotonic = false;
    }
  }
  CHECK(monotonic);
}

void testRadialGradient() {
  auto shape = makeShape(swf::Rect{0, 1000, 0, 1000});  // 50 x 50 px, radius 500 twips
  // Radius 1 in gradient space == 16384 twips, so scale = 16384/500.
  addGradientFill(shape, swf::FillType::RadialGradient, 32.768f, 32.768f, -16384, -16384,
                  swf::Rgba{0, 0, 255, 255}, swf::Rgba{255, 0, 0, 255});
  addStraightRect(shape, 0, 0, 1000, 1000);

  const auto result = raster(shape);
  const auto centre = result.surface.getPixel(25, 25);
  const auto midway = result.surface.getPixel(37, 25);
  const auto edge = result.surface.getPixel(48, 25);

  // The nearest pixel centre sits ~14 twips from the true centre, so allow a
  // sliver of interpolation at t ~= 0.03.
  CHECK(centre.b >= 240 && centre.r <= 15);
  CHECK(near(midway.r, 127, 20));
  CHECK(near(midway.b, 127, 20));
  CHECK(edge.r >= 230 && edge.b <= 25);

  // Radius grows outward: blue falls and red rises.
  CHECK(centre.b > midway.b);
  CHECK(midway.b > edge.b);
  CHECK(centre.r < midway.r);
  CHECK(midway.r < edge.r);
}

void testStroke() {
  auto shape = makeShape(swf::Rect{0, 2000, 0, 1000});  // 100 x 50 px
  addLineStyle(shape, 200, kBlue);                      // 10 px wide
  shape.records.emplace_back(moveTo(0, 500, -1, 1));
  shape.records.emplace_back(edge(2000, 0));

  const auto result = raster(shape);
  CHECK(result.surface.getPixel(50, 25) == kBlue);
  CHECK(result.surface.getPixel(50, 22) == kBlue);
  CHECK(result.surface.getPixel(50, 28) == kBlue);
  CHECK(result.surface.getPixel(50, 18).a == 0);
  CHECK(result.surface.getPixel(50, 32).a == 0);

  // Stroking spans a 10 px band across the surface.
  const std::size_t covered = visiblePixels(result.surface);
  CHECK(covered > 900 && covered < 1100);
}

/// Premultiplied pixels must always satisfy r, g, b <= a (Ruffle's blend shader
/// invariant). A channel above alpha divides out of range on the next read and
/// turns a fade into a smear.
void checkPremultiplied(const reflash::Surface& surface, const char* what) {
  for (int y = 0; y < surface.height(); ++y) {
    for (int x = 0; x < surface.width(); ++x) {
      const std::uint32_t pixel = surface.getPremultiplied(x, y);
      const unsigned a = (pixel >> 24) & 0xFFu;
      const unsigned r = pixel & 0xFFu;
      const unsigned g = (pixel >> 8) & 0xFFu;
      const unsigned b = (pixel >> 16) & 0xFFu;
      if (r > a || g > a || b > a) {
        std::fprintf(stderr, "premultiplied invariant broken by %s at (%d,%d): %u,%u,%u a=%u\n",
                     what, x, y, r, g, b, a);
        CHECK(false);
        return;
      }
    }
  }
  CHECK(true);
}

void testPremultipliedInvariant() {
  // Straight colour -> premultiplied storage never exceeds alpha, even at the
  // rounding edges.
  for (int value = 0; value <= 255; ++value) {
    for (int alpha = 0; alpha <= 255; alpha += 5) {
      const std::uint32_t pixel = reflash::Surface::premultiply(
          reflash::Rgba8{static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value),
                         static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(alpha)});
      const unsigned a = (pixel >> 24) & 0xFFu;
      CHECK((pixel & 0xFFu) <= a);
      CHECK(((pixel >> 8) & 0xFFu) <= a);
      CHECK(((pixel >> 16) & 0xFFu) <= a);
    }
  }

  // Additive blending brightens without letting a channel pass alpha.
  reflash::Surface texture_pixels{4, 4, reflash::Rgba8{220, 30, 200, 160}};
  reflash::Surface target{16, 16};
  reflash::BackendSW backend;
  backend.beginFrame(target);
  const auto texture = backend.createTexture(texture_pixels);
  CHECK(texture != reflash::kNoTexture);

  reflash::DrawItem item;
  item.texture = texture;
  item.transform = reflash::Mat2D::translation(4.0f, 4.0f) * reflash::Mat2D::scaling(4.0f, 4.0f);
  item.blend = reflash::BlendMode::Add;
  item.color.add_r = 120.0f;  // pushes red past the source alpha
  item.color.mul_a = 0.6f;
  backend.drawBatch(std::span<const reflash::DrawItem>{&item, 1});

  // A second additive pass over the same pixels must stay inside the invariant.
  reflash::DrawItem again = item;
  again.blend = reflash::BlendMode::Screen;
  backend.drawBatch(std::span<const reflash::DrawItem>{&again, 1});
  backend.endFrame();

  checkPremultiplied(target, "additive/screen composite");

  // The visible result still brightened rather than collapsing to a solid block.
  const auto pixel = target.getPixel(5, 5);
  CHECK(pixel.a > 0);
  CHECK(pixel.r >= 200);
}

void testQuadCompositing() {
  reflash::Surface texture_pixels{4, 4, reflash::Rgba8{100, 50, 200, 255}};
  reflash::Surface target{16, 16};

  reflash::BackendSW backend;
  backend.beginFrame(target);
  const auto texture = backend.createTexture(texture_pixels);
  CHECK(texture != reflash::kNoTexture);
  CHECK(backend.textureCount() == 1);

  reflash::DrawItem item;
  item.texture = texture;
  item.transform = reflash::Mat2D::translation(3.0f, 4.0f) * reflash::Mat2D::scaling(4.0f, 4.0f);
  item.color.mul_r = 0.5f;
  item.color.mul_g = 0.5f;
  item.color.mul_b = 0.5f;
  item.color.add_r = 10.0f;
  item.color.add_g = 20.0f;
  item.color.add_b = 30.0f;

  backend.drawBatch(std::span<const reflash::DrawItem>{&item, 1});
  backend.endFrame();

  const auto inside = target.getPixel(5, 6);
  CHECK(inside.r == 60);   // 100 * 0.5 + 10
  CHECK(inside.g == 45);   // 50 * 0.5 + 20
  CHECK(inside.b == 130);  // 200 * 0.5 + 30
  CHECK(inside.a == 255);

  CHECK(target.getPixel(2, 6).a == 0);
  CHECK(target.getPixel(8, 6).a == 0);
  CHECK(target.getPixel(5, 3).a == 0);
  CHECK(target.getPixel(5, 9).a == 0);

  // The quad covers 4x4 pixels of the 16x16 target.
  CHECK(visiblePixels(target) == 16);

  backend.releaseTexture(texture);
  CHECK(backend.textureCount() == 0);
}

void testQuadAlpha() {
  reflash::Surface texture_pixels{2, 2, reflash::Rgba8{0, 0, 0, 255}};
  reflash::Surface target{4, 4, reflash::kOpaqueWhite};

  reflash::BackendSW backend;
  backend.beginFrame(target);
  const auto texture = backend.createTexture(texture_pixels);

  reflash::DrawItem item;
  item.texture = texture;
  item.transform = reflash::Mat2D::scaling(4.0f, 4.0f);
  item.color.mul_a = 0.5f;
  backend.drawBatch(std::span<const reflash::DrawItem>{&item, 1});
  backend.endFrame();

  const auto blended = target.getPixel(2, 2);
  CHECK(blended.a == 255);
  CHECK(near(blended.r, 127, 1));
  CHECK(near(blended.g, 127, 1));
  CHECK(near(blended.b, 127, 1));

  // Erase removes coverage instead of painting.
  reflash::Surface erase_target{2, 2, reflash::kOpaqueBlack};
  backend.beginFrame(erase_target);
  item.blend = reflash::BlendMode::Erase;
  item.color = reflash::ColorTransform{};
  backend.drawBatch(std::span<const reflash::DrawItem>{&item, 1});
  backend.endFrame();
  CHECK(erase_target.getPixel(0, 0).a == 0);
}

void testMatrixHelpers() {
  const auto matrix = reflash::Mat2D::translation(10.0f, 20.0f) * reflash::Mat2D::scaling(2.0f, 3.0f);
  const auto point = matrix.apply(reflash::Vec2{1.0f, 1.0f});
  CHECK(point.x == 12.0f);
  CHECK(point.y == 23.0f);

  const auto inverse = matrix.inverse();
  CHECK(inverse.has_value());
  if (inverse) {
    const auto restored = inverse->apply(point);
    CHECK(near(static_cast<std::uint8_t>(restored.x * 100.0f), 100, 0));
    CHECK(near(static_cast<std::uint8_t>(restored.y * 100.0f), 100, 0));
  }

  const reflash::Mat2D singular{0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
  CHECK(!singular.inverse().has_value());

  const auto rotated = reflash::Mat2D::rotation(1.5707963f).apply(reflash::Vec2{1.0f, 0.0f});
  CHECK(near(static_cast<std::uint8_t>(std::abs(rotated.x) * 100.0f), 0, 1));
  CHECK(near(static_cast<std::uint8_t>(rotated.y * 100.0f), 100, 1));
}

void testAntialiasToggle() {
  auto shape = makeShape(swf::Rect{0, 1000, 0, 1000});
  addSolidFill(shape, kRed);
  // A diagonal edge produces partial coverage with AA but not without.
  shape.records.emplace_back(moveTo(0, 0, 1, -1));
  shape.records.emplace_back(edge(1000, 0));
  shape.records.emplace_back(edge(-1000, 1000));
  shape.records.emplace_back(edge(0, -1000));

  reflash::RasterOptions smooth;
  smooth.antialias = true;
  reflash::RasterOptions hard;
  hard.antialias = false;

  const auto soft_result = raster(shape, smooth);
  const auto hard_result = raster(shape, hard);

  bool soft_has_partial = false;
  bool hard_has_partial = false;
  for (const auto pixel : soft_result.surface.pixels()) {
    const auto alpha = static_cast<unsigned>(pixel >> 24);
    if (alpha > 0 && alpha < 255) {
      soft_has_partial = true;
    }
  }
  for (const auto pixel : hard_result.surface.pixels()) {
    const auto alpha = static_cast<std::uint32_t>(pixel >> 24);
    if (alpha > 0 && alpha < 255) {
      hard_has_partial = true;
    }
  }
  CHECK(soft_has_partial);
  CHECK(!hard_has_partial);
}

void testRasterErrorHandling() {
  auto shape = makeShape(swf::Rect{0, 100, 0, 100});
  addSolidFill(shape, kRed);
  addStraightRect(shape, 0, 0, 100, 100);

  reflash::RasterOptions options;
  options.scale = 0.0f;
  swf::Diagnostic diagnostic;
  CHECK(!reflash::rasterizeShape(shape, options, &diagnostic));
  CHECK(!diagnostic.message.empty());

  // Degenerate bounds still yield a 1x1 surface instead of an empty one.
  auto empty_shape = makeShape(swf::Rect{0, 0, 0, 0});
  const auto result = reflash::rasterizeShape(empty_shape, {}, &diagnostic);
  CHECK(result.has_value());
  if (result) {
    CHECK(result->surface.width() == 1);
    CHECK(result->surface.height() == 1);
  }
}

}  // namespace

int main() {
  std::printf("render tests\n");

  testSurfaceBasics();
  testPpmRoundTrip();
  testSolidRectangle();
  testSolidTriangle();
  testCurvedCircle();
  testFillRules();
  testFillStyle0EdgesAreReversed();
  testContourSegmentsAreStitched();
  testOpenStrokeIsNotClosed();
  testCurveToleranceScalesWithZoom();
  testLinearGradient();
  testRadialGradient();
  testStroke();
  testQuadCompositing();
  testPremultipliedInvariant();
  testQuadAlpha();
  testMatrixHelpers();
  testAntialiasToggle();
  testRasterErrorHandling();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all checks passed\n");
  return 0;
}
