#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "render/backend.h"
#include "render/surface.h"
#include "swf/shape.h"
#include "swf/types.h"

namespace reflash {

/// One flattened contour: straight segments only, in shape space (twips).
struct SubPath {
  std::vector<Vec2> points;
  /// True when the contour was explicitly closed (matters for strokes only;
  /// fills are always implicitly closed).
  bool closed{false};
};

struct FillPath {
  /// Internal identity: encodes the style generation and index so that a style
  /// redefined by a StyleChangeRecord starts a fresh contour set.
  std::uint32_t key{0};
  /// Style index in the SWF style array (1-based) at the time of the record.
  std::uint16_t style_index{0};
  /// Resolved copy of the style, so inline style redefinitions stay correct.
  swf::FillStyle style{};
  /// Shape winding rule: even-odd unless DefineShape4 asked for non-zero.
  bool even_odd{true};
  std::vector<SubPath> subpaths;
};

struct StrokePath {
  std::uint32_t key{0};
  std::uint16_t style_index{0};
  swf::LineStyle style{};
  std::vector<SubPath> subpaths;
};

struct FlattenedShape {
  swf::Rect bounds{};
  std::vector<FillPath> fills;
  std::vector<StrokePath> strokes;

  std::size_t pointCount() const noexcept;
};

struct RasterOptions {
  /// Zoom on top of the SWF mapping of 20 twips per pixel (1.0 = 1:1).
  float scale{1.0f};
  /// Resolves a bitmap fill's character id to decoded pixels (premultiplied
  /// RGBA8). Fills whose bitmap is missing draw magenta so gaps stay visible.
  std::function<const Surface*(std::uint16_t character_id)> bitmap_lookup;
  bool antialias{true};
  /// Sub-scanlines per pixel row; 1 gives hard edges.
  unsigned vertical_samples{4};
  bool draw_fills{true};
  bool draw_strokes{true};
  Rgba8 background{0, 0, 0, 0};
};

struct RasterResult {
  Surface surface;
  /// Shape space (twips) to surface pixels.
  Mat2D shape_to_surface{};
  swf::Rect bounds{};
};

/// Converts a parsed shape into polylines grouped per fill and line style.
///
/// Flash stores an edge's fill on either side (fillStyle0 / fillStyle1); every
/// edge is appended to each selected style's contour and the contours are later
/// filled with the even-odd rule, which covers the usual single-fill case and
/// produces holes where an inner contour shares a style with an outer one.
/// Default curve flatness in twips (0.1 px at 20 twips per pixel, matching
/// lyon's default fill tolerance that Ruffle tessellates with).
constexpr float kDefaultFlatnessTwips = 2.0f;

FlattenedShape flattenShape(const swf::Shape& shape,
                            float tolerance_twips = kDefaultFlatnessTwips);

/// Rasterizes all fills and strokes of `shape` into a surface sized to its
/// bounds. Returns nullopt for a non-positive scale.
std::optional<RasterResult> rasterizeShape(const swf::Shape& shape, const RasterOptions& options = {},
                                           swf::Diagnostic* diagnostic = nullptr);

}  // namespace reflash
