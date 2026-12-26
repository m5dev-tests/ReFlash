#include "swf/shape.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace swf {
namespace {

constexpr float kFixed16Scale = 1.0f / 65536.0f;
constexpr float kFixed8Scale = 1.0f / 256.0f;

/// Parses SHAPEWITHSTYLE and its nested style arrays.
///
/// Reads tolerate truncation by latching `failed_` and returning zeroed values,
/// so callers can keep the parsing code linear and check once at the end.
class ShapeParser {
 public:
  ShapeParser(std::span<const std::uint8_t> data, ShapeVersion version)
      : bits_(data), version_(version), rgba_(version != ShapeVersion::V1 &&
                                              version != ShapeVersion::V2) {}

  std::optional<Shape> parse(Diagnostic* diagnostic) {
    Shape shape;
    shape.version = version_;

    stage_ = "shape header";
    shape.character_id = u16();
    if (const auto bounds = bits_.readRect()) {
      shape.bounds = *bounds;
    } else {
      failed_ = true;
    }

    if (version_ == ShapeVersion::V4 && !failed_) {
      stage_ = "edge bounds";
      if (const auto edge_bounds = bits_.readRect()) {
        shape.edge_bounds = *edge_bounds;
      } else {
        failed_ = true;
      }
      stage_ = "shape flags";
      // Reserved UB[5], UsesFillWindingRule, UsesNonScalingStrokes, UsesScalingStrokes.
      const auto flags = ub(8);
      shape.uses_fill_winding_rule = (flags & 0x04) != 0;
    }

    if (!failed_) {
      stage_ = "fill styles";
      readFillStyleArray(shape.fill_styles);
    }
    if (!failed_) {
      stage_ = "line styles";
      readLineStyleArray(shape.line_styles);
    }

    std::uint32_t fill_bits = 0;
    std::uint32_t line_bits = 0;
    if (!failed_) {
      stage_ = "shape record bit counts";
      fill_bits = ub(4);
      line_bits = ub(4);
    }
    if (!failed_) {
      stage_ = "shape records";
      readShapeRecords(shape, fill_bits, line_bits);
    }

    if (failed_) {
      if (diagnostic != nullptr) {
        *diagnostic = diag_;
      }
      return std::nullopt;
    }
    return shape;
  }

  /// Glyph variant: a fill/line bit-count byte then records, one synthetic
  /// white fill style.
  std::optional<Shape> parseGlyph(Diagnostic* diagnostic, std::size_t* consumed) {
    Shape shape;
    shape.version = version_;
    stage_ = "glyph bit counts";
    const std::uint32_t fill_bits = ub(4);
    const std::uint32_t line_bits = ub(4);
    stage_ = "glyph records";
    readShapeRecords(shape, fill_bits, line_bits);
    if (failed_) {
      if (diagnostic != nullptr) {
        *diagnostic = diag_;
      }
      return std::nullopt;
    }
    if (consumed != nullptr) {
      *consumed = bits_.bytePosition();
    }

    FillStyle fill;
    fill.type = FillType::Solid;
    fill.color = Rgba{255, 255, 255, 255};
    shape.fill_styles.push_back(fill);
    for (auto& record : shape.records) {
      if (auto* change = std::get_if<StyleChangeRecord>(&record)) {
        change->has_fill0 = true;
        change->fill0 = 1;
      }
    }
    shape.bounds = glyphBounds(shape.records);
    return shape;
  }

  static Rect glyphBounds(const std::vector<ShapeRecord>& records) {
    Rect bounds{};
    bool any = false;
    const auto extend = [&bounds, &any](std::int32_t x, std::int32_t y) {
      if (!any) {
        bounds = Rect{x, x, y, y};
        any = true;
        return;
      }
      bounds.xmin = std::min(bounds.xmin, x);
      bounds.xmax = std::max(bounds.xmax, x);
      bounds.ymin = std::min(bounds.ymin, y);
      bounds.ymax = std::max(bounds.ymax, y);
    };
    std::int32_t x = 0;
    std::int32_t y = 0;
    for (const auto& record : records) {
      if (const auto* change = std::get_if<StyleChangeRecord>(&record)) {
        if (change->has_move_to) {
          x = change->move_x;
          y = change->move_y;
          extend(x, y);
        }
      } else if (const auto* edge = std::get_if<StraightEdgeRecord>(&record)) {
        x += edge->dx;
        y += edge->dy;
        extend(x, y);
      } else if (const auto* curve = std::get_if<CurvedEdgeRecord>(&record)) {
        extend(x + curve->control_dx, y + curve->control_dy);
        x += curve->anchor_dx;
        y += curve->anchor_dy;
        extend(x, y);
      }
    }
    return bounds;
  }

 private:
  bool fail() {
    diag_ = Diagnostic{std::string{"truncated or malformed "} + std::string{stage_},
                       bits_.bytePosition()};
    failed_ = true;
    return false;
  }

  std::uint32_t ub(unsigned count) {
    const auto value = bits_.readUnsignedBits(count);
    if (!value) {
      fail();
      return 0;
    }
    return *value;
  }

  std::int32_t sb(unsigned count) {
    const auto value = bits_.readSignedBits(count);
    if (!value) {
      fail();
      return 0;
    }
    return *value;
  }

  std::uint8_t u8() {
    const auto value = bits_.readAlignedU8();
    if (!value) {
      fail();
      return 0;
    }
    return *value;
  }

  std::uint16_t u16() {
    const auto value = bits_.readAlignedU16();
    if (!value) {
      fail();
      return 0;
    }
    return *value;
  }

  std::uint32_t u32() {
    const auto value = bits_.readAlignedU32();
    if (!value) {
      fail();
      return 0;
    }
    return *value;
  }

  float fixed8() {
    const auto raw = static_cast<std::int16_t>(u16());
    return static_cast<float>(raw) * kFixed8Scale;
  }

  Rgba color() {
    Rgba out;
    out.r = u8();
    out.g = u8();
    out.b = u8();
    if (rgba_) {
      out.a = u8();
    }
    return out;
  }

  Matrix matrix() {
    Matrix out;
    if (ub(1) != 0) {
      const auto nbits = ub(5);
      out.scale_x = static_cast<float>(sb(nbits)) * kFixed16Scale;
      out.scale_y = static_cast<float>(sb(nbits)) * kFixed16Scale;
    }
    if (ub(1) != 0) {
      const auto nbits = ub(5);
      out.rotate_skew0 = static_cast<float>(sb(nbits)) * kFixed16Scale;
      out.rotate_skew1 = static_cast<float>(sb(nbits)) * kFixed16Scale;
    }
    const auto nbits = ub(5);
    out.translate_x = sb(nbits);
    out.translate_y = sb(nbits);
    // MATRIX records are byte aligned (SWF v19, "The MATRIX record"): the
    // gradient or bitmap payload that follows starts on a byte boundary.
    bits_.alignToByte();
    return out;
  }

  void readFillStyleArray(std::vector<FillStyle>& styles) {
    std::uint32_t count = u8();
    if (count == 0xFF) {
      count = u16();
    }
    styles.clear();
    styles.reserve(std::min<std::uint32_t>(count, 1024));
    for (std::uint32_t i = 0; i < count && !failed_; ++i) {
      styles.push_back(readFillStyle());
    }
  }

  FillStyle readFillStyle() {
    FillStyle style;
    style.type = static_cast<FillType>(u8());
    switch (style.type) {
      case FillType::Solid:
        style.color = color();
        break;
      case FillType::LinearGradient:
      case FillType::RadialGradient:
        style.gradient_matrix = matrix();
        style.gradient = gradient(false);
        break;
      case FillType::FocalGradient:
        style.gradient_matrix = matrix();
        style.gradient = gradient(true);
        break;
      case FillType::BitmapRepeat:
      case FillType::BitmapClamp:
      case FillType::BitmapRepeatNonSmoothed:
      case FillType::BitmapClampNonSmoothed:
        style.bitmap_id = u16();
        style.bitmap_matrix = matrix();
        break;
      default:
        fail();
        break;
    }
    return style;
  }

  Gradient gradient(bool focal) {
    Gradient out;
    out.spread = static_cast<GradientSpread>(ub(2));
    out.interpolation = static_cast<GradientInterpolation>(ub(2));
    const auto count = ub(4);
    out.records.reserve(std::min<std::uint32_t>(count, 16));
    for (std::uint32_t i = 0; i < count && !failed_; ++i) {
      GradientRecord record;
      record.ratio = u8();
      record.color = color();
      out.records.push_back(record);
    }
    if (focal) {
      out.focal_point = fixed8();
    }
    return out;
  }

  void readLineStyleArray(std::vector<LineStyle>& styles) {
    std::uint32_t count = u8();
    if (count == 0xFF) {
      count = u16();
    }
    styles.clear();
    styles.reserve(std::min<std::uint32_t>(count, 1024));
    for (std::uint32_t i = 0; i < count && !failed_; ++i) {
      styles.push_back(version_ == ShapeVersion::V4 ? readLineStyle2() : readLineStyle());
    }
  }

  LineStyle readLineStyle() {
    LineStyle style;
    style.width = u16();
    style.color = color();
    return style;
  }

  LineStyle readLineStyle2() {
    LineStyle style;
    style.is_line_style2 = true;
    style.width = u16();
    style.start_cap = static_cast<LineCapStyle>(ub(2));
    style.join = static_cast<LineJoinStyle>(ub(2));
    style.fill = std::nullopt;
    const bool has_fill = ub(1) != 0;
    style.no_h_scale = ub(1) != 0;
    style.no_v_scale = ub(1) != 0;
    style.pixel_hinting = ub(1) != 0;
    (void)ub(5);  // reserved
    style.no_close = ub(1) != 0;
    style.end_cap = static_cast<LineCapStyle>(ub(2));
    if (style.join == LineJoinStyle::Miter) {
      style.miter_limit = fixed8();
    }
    if (has_fill) {
      style.fill = readFillStyle();
    } else {
      style.color = color();
    }
    return style;
  }

  /// MORPHFILLSTYLE: like FILLSTYLE but every colour is a start/end pair. Only
  /// the start half is kept; morph rendering interpolates geometry, not paint.
  FillStyle readMorphFillStyle() {
    FillStyle style;
    style.type = static_cast<FillType>(u8());
    switch (style.type) {
      case FillType::Solid:
        style.color = color();
        (void)color();
        break;
      case FillType::LinearGradient:
      case FillType::RadialGradient:
        style.gradient_matrix = matrix();
        style.gradient = morphGradient(false);
        break;
      case FillType::FocalGradient:
        style.gradient_matrix = matrix();
        style.gradient = morphGradient(true);
        break;
      case FillType::BitmapRepeat:
      case FillType::BitmapClamp:
      case FillType::BitmapRepeatNonSmoothed:
      case FillType::BitmapClampNonSmoothed:
        style.bitmap_id = u16();
        style.bitmap_matrix = matrix();
        break;
      default:
        fail();
        break;
    }
    return style;
  }

  Gradient morphGradient(bool focal) {
    Gradient out;
    out.spread = static_cast<GradientSpread>(ub(2));
    out.interpolation = static_cast<GradientInterpolation>(ub(2));
    const auto count = ub(4);
    out.records.reserve(std::min<std::uint32_t>(count, 16));
    for (std::uint32_t i = 0; i < count && !failed_; ++i) {
      GradientRecord record;
      record.ratio = u8();
      record.color = color();
      (void)u8();
      (void)color();
      out.records.push_back(record);
    }
    if (focal) {
      out.focal_point = fixed8();
    }
    return out;
  }

  void readMorphFillStyleArray(std::vector<FillStyle>& styles) {
    std::uint32_t count = u8();
    if (count == 0xFF) {
      count = u16();
    }
    styles.clear();
    styles.reserve(std::min<std::uint32_t>(count, 1024));
    for (std::uint32_t i = 0; i < count && !failed_; ++i) {
      styles.push_back(readMorphFillStyle());
    }
  }

  LineStyle readMorphLineStyle(bool v2) {
    LineStyle style;
    style.is_line_style2 = v2;
    style.width = u16();
    (void)u16();
    if (!v2) {
      style.color = color();
      (void)color();
      return style;
    }
    style.start_cap = static_cast<LineCapStyle>(ub(2));
    style.join = static_cast<LineJoinStyle>(ub(2));
    const bool has_fill = ub(1) != 0;
    style.no_h_scale = ub(1) != 0;
    style.no_v_scale = ub(1) != 0;
    style.pixel_hinting = ub(1) != 0;
    (void)ub(5);
    style.no_close = ub(1) != 0;
    style.end_cap = static_cast<LineCapStyle>(ub(2));
    if (style.join == LineJoinStyle::Miter) {
      style.miter_limit = fixed8();
    }
    if (has_fill) {
      style.fill = readMorphFillStyle();
    } else {
      style.color = color();
      (void)color();
    }
    return style;
  }

  void readMorphLineStyleArray(std::vector<LineStyle>& styles, bool v2) {
    std::uint32_t count = u8();
    if (count == 0xFF) {
      count = u16();
    }
    styles.clear();
    styles.reserve(std::min<std::uint32_t>(count, 1024));
    for (std::uint32_t i = 0; i < count && !failed_; ++i) {
      styles.push_back(readMorphLineStyle(v2));
    }
  }

 public:
  std::optional<MorphShape> parseMorph(bool v2, Diagnostic* diagnostic) {
    MorphShape out;
    out.start.version = ShapeVersion::V3;
    out.end.version = ShapeVersion::V3;

    stage_ = "morph shape header";
    out.character_id = u16();
    if (const auto bounds = bits_.readRect()) {
      out.bounds = *bounds;
    } else {
      failed_ = true;
    }
    if (!failed_) {
      if (const auto bounds = bits_.readRect()) {
        out.end_bounds = *bounds;
      } else {
        failed_ = true;
      }
    }
    if (v2 && !failed_) {
      stage_ = "morph edge bounds";
      (void)bits_.readRect();
      (void)bits_.readRect();
      stage_ = "morph shape flags";
      (void)ub(8);
    }
    std::uint32_t end_offset = 0;
    // `Offset` counts from the end of the header, which is where the start
    // shape's styles begin.
    std::size_t end_start = 0;
    if (!failed_) {
      stage_ = "morph end offset";
      end_offset = u32();
      end_start = bits_.bytePosition() + end_offset;
    }
    if (!failed_) {
      stage_ = "morph fill styles";
      readMorphFillStyleArray(out.start.fill_styles);
    }
    if (!failed_) {
      stage_ = "morph line styles";
      readMorphLineStyleArray(out.start.line_styles, v2);
    }
    std::uint32_t fill_bits = 0;
    std::uint32_t line_bits = 0;
    if (!failed_) {
      stage_ = "morph record bit counts";
      fill_bits = ub(4);
      line_bits = ub(4);
    }
    if (!failed_) {
      stage_ = "morph start records";
      readShapeRecords(out.start, fill_bits, line_bits);
    }
    if (!failed_) {
      // The end shape shares the morph style arrays and stores only its edges,
      // which start with their own fill/line bit counts.
      stage_ = "morph end records";
      bits_.seekBytes(end_start);
      out.end.fill_styles = out.start.fill_styles;
      out.end.line_styles = out.start.line_styles;
      const std::uint32_t end_fill_bits = ub(4);
      const std::uint32_t end_line_bits = ub(4);
      readShapeRecords(out.end, end_fill_bits, end_line_bits);
    }

    if (failed_) {
      if (diagnostic != nullptr) {
        *diagnostic = diag_;
      }
      return std::nullopt;
    }
    out.start.character_id = out.character_id;
    out.end.character_id = out.character_id;
    out.start.bounds = out.bounds;
    out.end.bounds = out.end_bounds;
    return out;
  }

 private:
  void readShapeRecords(Shape& shape, std::uint32_t fill_bits, std::uint32_t line_bits) {
    while (!failed_) {
      if (ub(1) == 0) {
        // EndShapeRecord is a type flag plus five zeroed state flags.
        const auto flags = ub(5);
        if (flags == 0) {
          break;
        }
        StyleChangeRecord change;
        change.new_styles = (flags & 0x10) != 0;
        change.has_line = (flags & 0x08) != 0;
        change.has_fill1 = (flags & 0x04) != 0;
        change.has_fill0 = (flags & 0x02) != 0;
        change.has_move_to = (flags & 0x01) != 0;

        if (change.has_move_to) {
          const auto move_bits = ub(5);
          change.move_x = sb(move_bits);
          change.move_y = sb(move_bits);
        }
        if (change.has_fill0) {
          change.fill0 = static_cast<std::uint16_t>(ub(fill_bits));
        }
        if (change.has_fill1) {
          change.fill1 = static_cast<std::uint16_t>(ub(fill_bits));
        }
        if (change.has_line) {
          change.line = static_cast<std::uint16_t>(ub(line_bits));
        }
        if (change.new_styles) {
          stage_ = "inline fill styles";
          readFillStyleArray(change.fill_styles);
          stage_ = "inline line styles";
          readLineStyleArray(change.line_styles);
          stage_ = "inline style bit counts";
          fill_bits = ub(4);
          line_bits = ub(4);
          change.num_fill_bits = static_cast<std::uint8_t>(fill_bits);
          change.num_line_bits = static_cast<std::uint8_t>(line_bits);
        }
        shape.records.emplace_back(std::move(change));
        continue;
      }

      const bool straight = ub(1) != 0;
      const auto edge_bits = ub(4) + 2;
      if (straight) {
        StraightEdgeRecord edge;
        if (ub(1) != 0) {
          edge.dx = sb(edge_bits);
          edge.dy = sb(edge_bits);
        } else if (ub(1) != 0) {
          edge.dy = sb(edge_bits);
        } else {
          edge.dx = sb(edge_bits);
        }
        shape.records.emplace_back(edge);
      } else {
        CurvedEdgeRecord edge;
        edge.control_dx = sb(edge_bits);
        edge.control_dy = sb(edge_bits);
        edge.anchor_dx = sb(edge_bits);
        edge.anchor_dy = sb(edge_bits);
        shape.records.emplace_back(edge);
      }
    }
    bits_.alignToByte();
  }

  BitReader bits_;
  ShapeVersion version_;
  bool rgba_{false};
  bool failed_{false};
  std::string_view stage_{"shape data"};
  Diagnostic diag_{};
};

}  // namespace

std::string_view fillTypeName(FillType type) noexcept {
  switch (type) {
    case FillType::Solid:
      return "solid";
    case FillType::LinearGradient:
      return "linear gradient";
    case FillType::RadialGradient:
      return "radial gradient";
    case FillType::FocalGradient:
      return "focal gradient";
    case FillType::BitmapRepeat:
      return "bitmap (repeat)";
    case FillType::BitmapClamp:
      return "bitmap (clamp)";
    case FillType::BitmapRepeatNonSmoothed:
      return "bitmap (repeat, non-smoothed)";
    case FillType::BitmapClampNonSmoothed:
      return "bitmap (clamp, non-smoothed)";
  }
  return "unknown";
}

std::optional<ShapeVersion> shapeVersionFor(TagCode code) noexcept {
  switch (code) {
    case TagCode::DefineShape:
      return ShapeVersion::V1;
    case TagCode::DefineShape2:
      return ShapeVersion::V2;
    case TagCode::DefineShape3:
      return ShapeVersion::V3;
    case TagCode::DefineShape4:
      return ShapeVersion::V4;
    default:
      return std::nullopt;
  }
}

std::size_t Shape::straightEdgeCount() const noexcept {
  std::size_t count = 0;
  for (const auto& record : records) {
    if (std::holds_alternative<StraightEdgeRecord>(record)) {
      ++count;
    }
  }
  return count;
}

std::size_t Shape::curvedEdgeCount() const noexcept {
  std::size_t count = 0;
  for (const auto& record : records) {
    if (std::holds_alternative<CurvedEdgeRecord>(record)) {
      ++count;
    }
  }
  return count;
}

std::optional<Shape> parseShape(std::span<const std::uint8_t> data, ShapeVersion version,
                                Diagnostic* diagnostic) {
  ShapeParser parser{data, version};
  return parser.parse(diagnostic);
}

std::optional<Shape> parseGlyphShape(std::span<const std::uint8_t> data, std::size_t* consumed,
                                     Diagnostic* diagnostic) {
  ShapeParser parser{data, ShapeVersion::V2};
  return parser.parseGlyph(diagnostic, consumed);
}

std::optional<MorphShape> parseMorphShape(std::span<const std::uint8_t> data, TagCode code,
                                          Diagnostic* diagnostic) {
  const bool v2 = code == TagCode::DefineMorphShape2;
  if (!v2 && code != TagCode::DefineMorphShape) {
    if (diagnostic != nullptr) {
      *diagnostic = Diagnostic{"tag is not a DefineMorphShape variant", 0};
    }
    return std::nullopt;
  }
  ShapeParser parser{data, ShapeVersion::V3};
  return parser.parseMorph(v2, diagnostic);
}

namespace {

float lerp(float a, float b, float t) noexcept { return a + (b - a) * t; }

std::int32_t lerpTwips(std::int32_t a, std::int32_t b, float t) noexcept {
  return static_cast<std::int32_t>(std::lround(static_cast<double>(a) +
                                               static_cast<double>(b - a) * t));
}

Rect lerpRect(const Rect& a, const Rect& b, float t) noexcept {
  return Rect{lerpTwips(a.xmin, b.xmin, t), lerpTwips(a.xmax, b.xmax, t),
              lerpTwips(a.ymin, b.ymin, t), lerpTwips(a.ymax, b.ymax, t)};
}

ShapeRecord lerpRecord(const ShapeRecord& a, const ShapeRecord& b, float t) {
  if (const auto* change_a = std::get_if<StyleChangeRecord>(&a)) {
    const auto* change_b = std::get_if<StyleChangeRecord>(&b);
    StyleChangeRecord out = *change_a;
    if (change_b != nullptr && change_a->has_move_to && change_b->has_move_to) {
      out.move_x = lerpTwips(change_a->move_x, change_b->move_x, t);
      out.move_y = lerpTwips(change_a->move_y, change_b->move_y, t);
    }
    return out;
  }
  if (const auto* edge_a = std::get_if<StraightEdgeRecord>(&a)) {
    if (const auto* edge_b = std::get_if<StraightEdgeRecord>(&b)) {
      return StraightEdgeRecord{lerpTwips(edge_a->dx, edge_b->dx, t),
                                lerpTwips(edge_a->dy, edge_b->dy, t)};
    }
    return *edge_a;
  }
  const auto& curve_a = std::get<CurvedEdgeRecord>(a);
  if (const auto* curve_b = std::get_if<CurvedEdgeRecord>(&b)) {
    return CurvedEdgeRecord{lerpTwips(curve_a.control_dx, curve_b->control_dx, t),
                            lerpTwips(curve_a.control_dy, curve_b->control_dy, t),
                            lerpTwips(curve_a.anchor_dx, curve_b->anchor_dx, t),
                            lerpTwips(curve_a.anchor_dy, curve_b->anchor_dy, t)};
  }
  return curve_a;
}

}  // namespace

Shape interpolateMorph(const MorphShape& morph, float ratio) {
  const float t = std::clamp(ratio, 0.0f, 1.0f);
  Shape out = morph.start;
  out.bounds = lerpRect(morph.bounds, morph.end_bounds, t);
  for (std::size_t i = 0; i < out.fill_styles.size() && i < morph.end.fill_styles.size(); ++i) {
    const Rgba& from = morph.start.fill_styles[i].color;
    const Rgba& to = morph.end.fill_styles[i].color;
    Rgba& color = out.fill_styles[i].color;
    color.r = static_cast<std::uint8_t>(std::lround(lerp(from.r, to.r, t)));
    color.g = static_cast<std::uint8_t>(std::lround(lerp(from.g, to.g, t)));
    color.b = static_cast<std::uint8_t>(std::lround(lerp(from.b, to.b, t)));
    color.a = static_cast<std::uint8_t>(std::lround(lerp(from.a, to.a, t)));
  }
  for (std::size_t i = 0; i < out.line_styles.size() && i < morph.end.line_styles.size(); ++i) {
    out.line_styles[i].width = static_cast<std::uint16_t>(
        std::lround(lerp(morph.start.line_styles[i].width, morph.end.line_styles[i].width, t)));
  }
  // Morph edges are parallel: pair them up so each point slides between the two
  // outlines. A list that diverges keeps its own records from that point on.
  const auto& from = morph.start.records;
  const auto& to = morph.end.records;
  std::vector<ShapeRecord> merged;
  merged.reserve(from.size());
  std::size_t j = 0;
  for (const auto& record : from) {
    if (j < to.size() && record.index() == to[j].index()) {
      merged.push_back(lerpRecord(record, to[j], t));
      ++j;
      continue;
    }
    merged.push_back(record);
  }
  out.records = std::move(merged);
  return out;
}

std::optional<Shape> parseShape(std::span<const std::uint8_t> data, TagCode code,
                                Diagnostic* diagnostic) {
  const auto version = shapeVersionFor(code);
  if (!version) {
    if (diagnostic != nullptr) {
      *diagnostic = Diagnostic{"tag is not a DefineShape variant", 0};
    }
    return std::nullopt;
  }
  return parseShape(data, *version, diagnostic);
}

}  // namespace swf
