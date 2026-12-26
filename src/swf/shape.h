#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

#include "swf/stream.h"
#include "swf/tags.h"
#include "swf/types.h"

namespace swf {

struct Rgb {
  std::uint8_t r{0};
  std::uint8_t g{0};
  std::uint8_t b{0};

  friend bool operator==(const Rgb&, const Rgb&) = default;
};

struct Rgba {
  std::uint8_t r{0};
  std::uint8_t g{0};
  std::uint8_t b{0};
  std::uint8_t a{255};

  friend bool operator==(const Rgba&, const Rgba&) = default;
};

/// SWF MATRIX: scale, rotate/skew and translate. Translations stay in twips.
struct Matrix {
  float scale_x{1.0f};
  float scale_y{1.0f};
  float rotate_skew0{0.0f};
  float rotate_skew1{0.0f};
  std::int32_t translate_x{0};
  std::int32_t translate_y{0};
};

enum class GradientSpread : std::uint8_t { Pad = 0, Reflect = 1, Repeat = 2 };
enum class GradientInterpolation : std::uint8_t { Rgb = 0, LinearRgb = 1 };

struct GradientRecord {
  std::uint8_t ratio{0};
  Rgba color{};
};

struct Gradient {
  GradientSpread spread{GradientSpread::Pad};
  GradientInterpolation interpolation{GradientInterpolation::Rgb};
  std::vector<GradientRecord> records;
  /// FIXED8 position of the focus, for focal gradients only.
  std::optional<float> focal_point;
};

enum class FillType : std::uint8_t {
  Solid = 0x00,
  LinearGradient = 0x10,
  RadialGradient = 0x12,
  FocalGradient = 0x13,
  BitmapRepeat = 0x40,
  BitmapClamp = 0x41,
  BitmapRepeatNonSmoothed = 0x42,
  BitmapClampNonSmoothed = 0x43,
};

std::string_view fillTypeName(FillType type) noexcept;

struct FillStyle {
  FillType type{FillType::Solid};
  Rgba color{};
  Matrix gradient_matrix{};
  Gradient gradient{};
  std::uint16_t bitmap_id{0};
  Matrix bitmap_matrix{};
};

enum class LineCapStyle : std::uint8_t { Round = 0, NoCap = 1, Square = 2 };
enum class LineJoinStyle : std::uint8_t { Round = 0, Bevel = 1, Miter = 2 };

struct LineStyle {
  /// Stroke width in twips.
  std::uint16_t width{0};
  Rgba color{};

  /// LINESTYLE2 fields, populated for DefineShape4 only.
  bool is_line_style2{false};
  LineCapStyle start_cap{LineCapStyle::Round};
  LineJoinStyle join{LineJoinStyle::Round};
  LineCapStyle end_cap{LineCapStyle::Round};
  float miter_limit{0.0f};
  bool no_h_scale{false};
  bool no_v_scale{false};
  bool pixel_hinting{false};
  bool no_close{false};
  std::optional<FillStyle> fill;
};

enum class ShapeVersion : std::uint8_t { V1, V2, V3, V4 };

/// Version tag of a DefineShape* tag, or nullopt for other tags.
std::optional<ShapeVersion> shapeVersionFor(TagCode code) noexcept;

struct StyleChangeRecord {
  bool has_move_to{false};
  std::int32_t move_x{0};
  std::int32_t move_y{0};

  bool has_fill0{false};
  bool has_fill1{false};
  bool has_line{false};
  std::uint16_t fill0{0};
  std::uint16_t fill1{0};
  std::uint16_t line{0};

  /// New styles carried inline by this record, replacing earlier ones.
  bool new_styles{false};
  std::vector<FillStyle> fill_styles;
  std::vector<LineStyle> line_styles;
  std::uint8_t num_fill_bits{0};
  std::uint8_t num_line_bits{0};
};

struct StraightEdgeRecord {
  std::int32_t dx{0};
  std::int32_t dy{0};
};

struct CurvedEdgeRecord {
  std::int32_t control_dx{0};
  std::int32_t control_dy{0};
  std::int32_t anchor_dx{0};
  std::int32_t anchor_dy{0};
};

using ShapeRecord = std::variant<StyleChangeRecord, StraightEdgeRecord, CurvedEdgeRecord>;

struct Shape {
  ShapeVersion version{ShapeVersion::V1};
  std::uint16_t character_id{0};
  Rect bounds{};
  /// DefineShape4 only.
  std::optional<Rect> edge_bounds;
  /// DefineShape4 UsesFillWindingRule: without it a shape fills even-odd, which
  /// is what Flash does for DefineShape..DefineShape3.
  bool uses_fill_winding_rule{false};
  std::vector<FillStyle> fill_styles;
  std::vector<LineStyle> line_styles;
  std::vector<ShapeRecord> records;

  std::size_t straightEdgeCount() const noexcept;
  std::size_t curvedEdgeCount() const noexcept;
  std::size_t edgeCount() const noexcept { return straightEdgeCount() + curvedEdgeCount(); }
};

/// A DefineMorphShape/DefineMorphShape2 character: two parallel shapes plus the
/// ratio that selects between them. Placement `ratio` values animate the morph.
struct MorphShape {
  std::uint16_t character_id{0};
  Rect bounds{};
  Rect end_bounds{};
  /// Start geometry and the start half of every fill/line style.
  Shape start{};
  /// End geometry; its styles mirror `start` and are kept for symmetry.
  Shape end{};
};

/// Parses the payload of a DefineMorphShape (tag 46) or DefineMorphShape2 (84).
std::optional<MorphShape> parseMorphShape(std::span<const std::uint8_t> data, TagCode code,
                                          Diagnostic* diagnostic = nullptr);

/// The shape a morph character draws at `ratio` (0 = start, 1 = end).
Shape interpolateMorph(const MorphShape& morph, float ratio);

/// Parses one font glyph: a SHAPE record with no style arrays and no bounds.
///
/// Glyph outlines carry no colours, so the result has a single solid white fill
/// style (index 1) and every style-change record selects it; callers recolour
/// the style before rasterizing. `bounds` is computed from the edges because
/// glyph records do not store one. `consumed`, when given, receives the number
/// of bytes the glyph occupied.
std::optional<Shape> parseGlyphShape(std::span<const std::uint8_t> data,
                                     std::size_t* consumed = nullptr,
                                     Diagnostic* diagnostic = nullptr);

/// Parses the payload of a DefineShape/2/3/4 tag.
std::optional<Shape> parseShape(std::span<const std::uint8_t> data, ShapeVersion version,
                                Diagnostic* diagnostic = nullptr);

/// Same, deriving the version from the tag code. Nullopt for non-shape tags.
std::optional<Shape> parseShape(std::span<const std::uint8_t> data, TagCode code,
                                Diagnostic* diagnostic = nullptr);

}  // namespace swf
