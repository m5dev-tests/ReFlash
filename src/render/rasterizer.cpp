#include "render/rasterizer.h"

#include <algorithm>
#include <optional>
#include <cmath>
#include <utility>

namespace reflash {
namespace {

constexpr int kMaxCurveDepth = 10;
constexpr float kTwipsPerPixel = 20.0f;

struct Segment {
  Vec2 a;
  Vec2 b;
};

template <typename... Fs>
struct Overloaded : Fs... {
  using Fs::operator()...;
};
template <typename... Fs>
Overloaded(Fs...) -> Overloaded<Fs...>;

float distanceToSegment(Vec2 point, Vec2 a, Vec2 b) {
  const float dx = b.x - a.x;
  const float dy = b.y - a.y;
  const float length_squared = dx * dx + dy * dy;
  if (length_squared <= 0.0f) {
    return std::hypot(point.x - a.x, point.y - a.y);
  }
  float t = ((point.x - a.x) * dx + (point.y - a.y) * dy) / length_squared;
  t = std::clamp(t, 0.0f, 1.0f);
  return std::hypot(point.x - (a.x + t * dx), point.y - (a.y + t * dy));
}

/// Adaptive quadratic subdivision: recurse while the control point is farther
/// than `tolerance` from the chord, or until the depth limit.
void flattenQuadratic(std::vector<Vec2>& out, Vec2 p0, Vec2 p1, Vec2 p2, float tolerance,
                      int depth) {
  if (depth >= kMaxCurveDepth || distanceToSegment(p1, p0, p2) <= tolerance) {
    out.push_back(p2);
    return;
  }
  const Vec2 p01{(p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f};
  const Vec2 p12{(p1.x + p2.x) * 0.5f, (p1.y + p2.y) * 0.5f};
  const Vec2 mid{(p01.x + p12.x) * 0.5f, (p01.y + p12.y) * 0.5f};
  flattenQuadratic(out, p0, p01, mid, tolerance, depth + 1);
  flattenQuadratic(out, mid, p12, p2, tolerance, depth + 1);
}

// ---------------------------------------------------------------------------
// Shape record conversion.
//
// Ported from Ruffle's `ShapeConverter` (render/src/shape_utils.rs, MIT OR
// Apache-2.0) - https://github.com/ruffle-rs/ruffle - adapted to this
// software rasterizer, which flattens curves itself instead of handing them to
// lyon. The rules that matter for real artwork:
//
//  * Flash fill paths are dual sided. fillStyle1 runs in the recorded direction
//    (the positive side); fillStyle0 describes the *same* outline in the
//    opposite direction, so its points are reversed when flushed. Sharing one
//    direction for both (the previous behaviour here) inverts the winding of
//    holes and of two-sided fills, which punches holes through calligraphy and
//    erases thin strokes.
//  * Edges arrive as an "edge soup": a run of one style can be interrupted by a
//    style change and resumed later, so segments are stitched by matching
//    endpoints instead of being closed eagerly at every interruption.
//  * A new (or redefined) style list starts a new drawing layer: everything is
//    flushed before the new styles take effect.
//  * Winding defaults to even-odd; only DefineShape4 shapes that set
//    UsesFillWindingRule fill non-zero.
// ---------------------------------------------------------------------------

/// One point of a path segment. A control point is always followed by its
/// anchor, which is how SWF records curves.
struct EdgePoint {
  Vec2 position{};
  bool is_bezier_control{false};
};

/// A continuous run of edges, directed for fills (winding matters) and
/// undirected for strokes.
class PathSegment {
 public:
  PathSegment() = default;
  explicit PathSegment(Vec2 start) : points_{EdgePoint{start, false}} {}

  void reset(Vec2 start) {
    points_.clear();
    points_.push_back(EdgePoint{start, false});
  }

  /// Flash fill paths are dual sided: reversing fillStyle0 links it onto the
  /// fillStyle1 outline instead of running alongside it.
  void flip() { std::reverse(points_.begin(), points_.end()); }

  void addPoint(EdgePoint point) { points_.push_back(point); }

  bool empty() const { return points_.size() <= 1; }
  const std::vector<EdgePoint>& points() const { return points_; }

  std::optional<Vec2> start() const {
    if (points_.empty()) {
      return std::nullopt;
    }
    return points_.front().position;
  }

  std::optional<Vec2> end() const {
    if (points_.empty()) {
      return std::nullopt;
    }
    return points_.back().position;
  }

  bool closed() const {
    const auto first = start();
    const auto last = end();
    return first.has_value() && last.has_value() && first->x == last->x && first->y == last->y;
  }

  /// Appends the tail of `other` (everything after its first point).
  void appendTailOf(const PathSegment& other) {
    points_.insert(points_.end(), other.points_.begin() + 1, other.points_.end());
  }

 private:
  std::vector<EdgePoint> points_;
};

/// All segments of one fill or stroke style, stitched as they arrive.
class PendingPath {
 public:
  void addSegment(PathSegment segment) {
    if (segment.empty()) {
      return;
    }
    bool start_open = true;
    bool end_open = true;
    std::size_t i = 0;
    while ((start_open || end_open) && i < segments_.size()) {
      auto& other = segments_[i];
      if (start_open && other.end() == segment.start()) {
        other.appendTailOf(segment);
        segment = std::move(segments_[i]);
        segments_[i] = std::move(segments_.back());
        segments_.pop_back();
        start_open = false;
      } else if (end_open && segment.end() == other.start()) {
        std::swap(other, segment);
        other.appendTailOf(segment);
        segment = std::move(segments_[i]);
        segments_[i] = std::move(segments_.back());
        segments_.pop_back();
        end_open = false;
      } else {
        ++i;
      }
    }
    segments_.push_back(std::move(segment));
  }

  void pushPath(PathSegment segment) { segments_.push_back(std::move(segment)); }

  bool empty() const { return segments_.empty(); }
  std::vector<PathSegment>& segments() { return segments_; }
  void clear() { segments_.clear(); }

 private:
  std::vector<PathSegment> segments_;
};

/// The path being accumulated for one active style.
class ActivePath {
 public:
  void addPoint(EdgePoint point) { segment_.addPoint(point); }

  void flushFill(Vec2 start, std::vector<PendingPath>& pending, bool flip) {
    if (style_id_ != 0 && !segment_.empty() && style_id_ <= pending.size()) {
      if (flip) {
        segment_.flip();
      }
      pending[style_id_ - 1].addSegment(segment_);
    }
    segment_.reset(start);
  }

  void flushStroke(Vec2 start, std::vector<PendingPath>& pending) {
    if (style_id_ != 0 && !segment_.empty() && style_id_ <= pending.size()) {
      pending[style_id_ - 1].pushPath(segment_);
    }
    segment_.reset(start);
  }

  void setStyle(std::uint16_t style_id) { style_id_ = style_id; }
  std::uint16_t style() const { return style_id_; }

 private:
  std::uint16_t style_id_{0};
  PathSegment segment_{Vec2{}};
};

/// Converts a stitched segment to a flattened polyline.
void flattenSegment(const PathSegment& segment, SubPath& out, float tolerance) {
  const auto& points = segment.points();
  if (points.empty()) {
    return;
  }
  out.points.push_back(points.front().position);
  for (std::size_t i = 1; i < points.size(); ++i) {
    if (!points[i].is_bezier_control) {
      out.points.push_back(points[i].position);
      continue;
    }
    if (i + 1 >= points.size()) {
      break;
    }
    const Vec2 from = out.points.back();
    const Vec2 control = points[i].position;
    const Vec2 anchor = points[i + 1].position;
    flattenQuadratic(out.points, from, control, anchor, tolerance, 0);
    ++i;
  }
  out.closed = segment.closed();
}

/// Walks shape records and fills per-style contour sets.
class Flattener {
 public:
  Flattener(FlattenedShape& out, float tolerance)
      : out_(out), tolerance_(tolerance) {}

  void run(const swf::Shape& shape) {
    fill_styles_ = shape.fill_styles;
    line_styles_ = shape.line_styles;
    out_.bounds = shape.bounds;
    even_odd_ = !shape.uses_fill_winding_rule;
    fills_.assign(fill_styles_.size(), PendingPath{});
    strokes_.assign(line_styles_.size(), PendingPath{});

    for (const auto& record : shape.records) {
      std::visit(Overloaded{
                     [this](const swf::StyleChangeRecord& change) { applyStyleChange(change); },
                     [this](const swf::StraightEdgeRecord& edge) {
                       cursor_ = Vec2{cursor_.x + static_cast<float>(edge.dx),
                                      cursor_.y + static_cast<float>(edge.dy)};
                       visitPoint(false);
                     },
                     [this](const swf::CurvedEdgeRecord& curve) {
                       cursor_ = Vec2{cursor_.x + static_cast<float>(curve.control_dx),
                                      cursor_.y + static_cast<float>(curve.control_dy)};
                       visitPoint(true);
                       cursor_ = Vec2{cursor_.x + static_cast<float>(curve.anchor_dx),
                                      cursor_.y + static_cast<float>(curve.anchor_dy)};
                       visitPoint(false);
                     },
                 },
                 record);
    }
    flushLayer();
  }

 private:
  void applyStyleChange(const swf::StyleChangeRecord& change) {
    if (change.has_move_to) {
      cursor_ = Vec2{static_cast<float>(change.move_x), static_cast<float>(change.move_y)};
      // The pen was lifted: the running paths end here.
      flushPaths();
    }
    if (change.new_styles) {
      // A new style list is also a new drawing layer.
      flushLayer();
      fill_styles_ = change.fill_styles;
      line_styles_ = change.line_styles;
      fills_.assign(fill_styles_.size(), PendingPath{});
      strokes_.assign(line_styles_.size(), PendingPath{});
      fill0_.setStyle(0);
      fill1_.setStyle(0);
      line_.setStyle(0);
    }
    if (change.has_fill1) {
      fill1_.flushFill(cursor_, fills_, false);
      fill1_.setStyle(validFillStyle(change.fill1));
    }
    if (change.has_fill0) {
      fill0_.flushFill(cursor_, fills_, true);
      fill0_.setStyle(validFillStyle(change.fill0));
    }
    if (change.has_line) {
      line_.flushStroke(cursor_, strokes_);
      line_.setStyle(validLineStyle(change.line));
    }
  }

  /// Fill id 0 means "no fill"; out-of-range ids are dropped rather than
  /// indexing past the style table.
  std::uint16_t validFillStyle(std::uint16_t id) const {
    return id <= fill_styles_.size() ? id : 0;
  }

  std::uint16_t validLineStyle(std::uint16_t id) const {
    return id <= line_styles_.size() ? id : 0;
  }

  void visitPoint(bool is_bezier_control) {
    const EdgePoint point{cursor_, is_bezier_control};
    // fillStyle1 is added first so the dual-sided pair keeps the same order.
    if (fill1_.style() != 0) {
      fill1_.addPoint(point);
    }
    if (fill0_.style() != 0) {
      fill0_.addPoint(point);
    }
    if (line_.style() != 0) {
      line_.addPoint(point);
    }
  }

  void flushPaths() {
    fill1_.flushFill(cursor_, fills_, false);
    fill0_.flushFill(cursor_, fills_, true);
    line_.flushStroke(cursor_, strokes_);
  }

  void flushLayer() {
    flushPaths();
    for (std::size_t i = 0; i < fills_.size() && i < fill_styles_.size(); ++i) {
      if (fills_[i].empty()) {
        continue;
      }
      FillPath path;
      path.key = (static_cast<std::uint32_t>(layer_) << 16) | static_cast<std::uint16_t>(i + 1);
      path.style_index = static_cast<std::uint16_t>(i + 1);
      path.style = fill_styles_[i];
      path.even_odd = even_odd_;
      for (const auto& segment : fills_[i].segments()) {
        SubPath subpath;
        flattenSegment(segment, subpath, tolerance_);
        if (subpath.points.size() >= 2) {
          path.subpaths.push_back(std::move(subpath));
        }
      }
      fills_[i].clear();
      if (!path.subpaths.empty()) {
        out_.fills.push_back(std::move(path));
      }
    }
    // Strokes paint on top of every fill of the same layer.
    for (std::size_t i = 0; i < strokes_.size() && i < line_styles_.size(); ++i) {
      if (strokes_[i].empty()) {
        continue;
      }
      StrokePath path;
      path.key = (static_cast<std::uint32_t>(layer_) << 16) | static_cast<std::uint16_t>(i + 1);
      path.style_index = static_cast<std::uint16_t>(i + 1);
      path.style = line_styles_[i];
      for (const auto& segment : strokes_[i].segments()) {
        SubPath subpath;
        flattenSegment(segment, subpath, tolerance_);
        if (subpath.points.size() >= 2) {
          path.subpaths.push_back(std::move(subpath));
        }
      }
      strokes_[i].clear();
      if (!path.subpaths.empty()) {
        out_.strokes.push_back(std::move(path));
      }
    }
    ++layer_;
  }

  FlattenedShape& out_;
  float tolerance_{kDefaultFlatnessTwips};
  std::vector<swf::FillStyle> fill_styles_;
  std::vector<swf::LineStyle> line_styles_;
  std::vector<PendingPath> fills_;
  std::vector<PendingPath> strokes_;
  ActivePath fill0_;
  ActivePath fill1_;
  ActivePath line_;
  Vec2 cursor_{};
  bool even_odd_{true};
  unsigned layer_{0};
};

Mat2D toMat2D(const swf::Matrix& matrix) {
  Mat2D out;
  out.a = matrix.scale_x;
  out.b = matrix.rotate_skew1;
  out.c = matrix.rotate_skew0;
  out.d = matrix.scale_y;
  out.tx = static_cast<float>(matrix.translate_x);
  out.ty = static_cast<float>(matrix.translate_y);
  return out;
}

Rgba8 toRgba8(const swf::Rgba& color) {
  return Rgba8{color.r, color.g, color.b, color.a};
}

Rgba8 lerpColor(Rgba8 a, Rgba8 b, float t) {
  const auto mix = [t](std::uint8_t from, std::uint8_t to) {
    const float value = static_cast<float>(from) + (static_cast<float>(to) - from) * t;
    return static_cast<std::uint8_t>(std::clamp(value + 0.5f, 0.0f, 255.0f));
  };
  return Rgba8{mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), mix(a.a, b.a)};
}

Rgba8 gradientColor(const swf::Gradient& gradient, float t) {
  if (gradient.records.empty()) {
    return kTransparent;
  }
  const auto& records = gradient.records;
  const float position = std::clamp(t, 0.0f, 1.0f) * 255.0f;
  if (position <= static_cast<float>(records.front().ratio)) {
    return toRgba8(records.front().color);
  }
  for (std::size_t i = 1; i < records.size(); ++i) {
    const auto& low = records[i - 1];
    const auto& high = records[i];
    if (position <= static_cast<float>(high.ratio)) {
      const float span = static_cast<float>(high.ratio) - static_cast<float>(low.ratio);
      const float local = span <= 0.0f ? 0.0f : (position - static_cast<float>(low.ratio)) / span;
      return lerpColor(toRgba8(low.color), toRgba8(high.color), local);
    }
  }
  return toRgba8(records.back().color);
}

float applySpread(float t, swf::GradientSpread spread) {
  switch (spread) {
    case swf::GradientSpread::Pad:
      return std::clamp(t, 0.0f, 1.0f);
    case swf::GradientSpread::Repeat:
      return t - std::floor(t);
    case swf::GradientSpread::Reflect: {
      float folded = std::fmod(t, 2.0f);
      if (folded < 0.0f) {
        folded += 2.0f;
      }
      return folded > 1.0f ? 2.0f - folded : folded;
    }
  }
  return std::clamp(t, 0.0f, 1.0f);
}

/// Gradient space is expressed in twips where the gradient spans the square
/// [-16384, 16384] (819.2 px): linear gradients run along x with
/// t = (x + 16384) / 32768, radial gradients have radius 16384, and the FIXED8
/// focal point therefore lands in its documented -1..1 range.
constexpr float kGradientHalfExtent = 16384.0f;

/// Samples a bitmap fill at a shape-space point (twips).
///
/// The fill matrix maps bitmap texel space (1 unit = 1 texel) to shape space,
/// so sampling inverts it. `repeat` tiles, `clamp` makes everything outside the
/// bitmap transparent.
Rgba8 sampleBitmapFill(const swf::FillStyle& style, Vec2 point, const Surface& bitmap) {
  const Mat2D matrix = toMat2D(style.bitmap_matrix);
  const auto inverse = matrix.inverse();
  if (!inverse) {
    return kTransparent;
  }
  const Vec2 texel = inverse->apply(point);
  const auto width = static_cast<float>(bitmap.width());
  const auto height = static_cast<float>(bitmap.height());

  const bool repeat = style.type == swf::FillType::BitmapRepeat ||
                      style.type == swf::FillType::BitmapRepeatNonSmoothed;
  if (!repeat) {
    if (texel.x < 0.0f || texel.y < 0.0f || texel.x >= width || texel.y >= height) {
      return kTransparent;
    }
  }

  const bool smoothed = style.type == swf::FillType::BitmapRepeat ||
                        style.type == swf::FillType::BitmapClamp;
  if (!smoothed) {
    auto x = static_cast<int>(std::floor(texel.x));
    auto y = static_cast<int>(std::floor(texel.y));
    if (repeat) {
      x = ((x % bitmap.width()) + bitmap.width()) % bitmap.width();
      y = ((y % bitmap.height()) + bitmap.height()) % bitmap.height();
    } else {
      x = std::clamp(x, 0, bitmap.width() - 1);
      y = std::clamp(y, 0, bitmap.height() - 1);
    }
    return bitmap.getPixel(x, y);
  }

  // Bilinear filtering on premultiplied texels keeps edge colours correct.
  const float u = texel.x - 0.5f;
  const float v = texel.y - 0.5f;
  const int x0 = static_cast<int>(std::floor(u));
  const int y0 = static_cast<int>(std::floor(v));
  const float fx = u - static_cast<float>(x0);
  const float fy = v - static_cast<float>(y0);
  const auto wrap = [](int value, int size) {
    const int wrapped = value % size;
    return wrapped < 0 ? wrapped + size : wrapped;
  };
  const auto fetch = [&](int x, int y) {
    if (repeat) {
      return bitmap.getPremultiplied(wrap(x, bitmap.width()), wrap(y, bitmap.height()));
    }
    return bitmap.getPremultiplied(std::clamp(x, 0, bitmap.width() - 1),
                                   std::clamp(y, 0, bitmap.height() - 1));
  };

  std::uint32_t accumulated[4] = {0, 0, 0, 0};
  const std::uint32_t corners[4] = {fetch(x0, y0), fetch(x0 + 1, y0), fetch(x0, y0 + 1),
                                    fetch(x0 + 1, y0 + 1)};
  const float weights[4] = {(1.0f - fx) * (1.0f - fy), fx * (1.0f - fy), (1.0f - fx) * fy,
                            fx * fy};
  for (int corner = 0; corner < 4; ++corner) {
    const auto pixel = corners[corner];
    for (int channel = 0; channel < 4; ++channel) {
      const auto value = static_cast<float>((pixel >> (channel * 8)) & 0xFFu);
      accumulated[channel] += static_cast<std::uint32_t>(value * weights[corner] + 0.5f);
    }
  }
  const auto blended = (std::min(accumulated[3], 255u) << 24) |
                       (std::min(accumulated[2], 255u) << 16) |
                       (std::min(accumulated[1], 255u) << 8) | std::min(accumulated[0], 255u);
  return Surface::unpremultiply(blended);
}

Rgba8 evaluateFill(const swf::FillStyle& style, Vec2 point, const RasterOptions& options) {
  switch (style.type) {
    case swf::FillType::Solid:
      return toRgba8(style.color);

    case swf::FillType::LinearGradient:
    case swf::FillType::RadialGradient:
    case swf::FillType::FocalGradient: {
      const Mat2D matrix = toMat2D(style.gradient_matrix);
      if (matrix.determinant() == 0.0f) {
        return kTransparent;
      }
      const Vec2 transformed = matrix.apply(point);
      const Vec2 local{transformed.x / kGradientHalfExtent, transformed.y / kGradientHalfExtent};
      float t = 0.0f;
      if (style.type == swf::FillType::LinearGradient) {
        t = (local.x + 1.0f) * 0.5f;
      } else {
        const float focal = style.gradient.focal_point.value_or(0.0f);
        if (style.type == swf::FillType::RadialGradient || focal == 0.0f) {
          t = std::hypot(local.x, local.y);
        } else {
          // Cones centred on the focus: solve |p - f*(1-t)| = t for t.
          const float denom = 1.0f - focal * focal;
          const float dx = local.x - focal;
          const float distance_squared = dx * dx + local.y * local.y;
          if (denom <= 1e-6f) {
            t = std::sqrt(distance_squared);
          } else {
            const float b = dx * focal;
            t = (b + std::sqrt(std::max(0.0f, b * b + distance_squared * denom))) / denom;
          }
        }
      }
      return gradientColor(style.gradient, applySpread(t, style.gradient.spread));
    }

    case swf::FillType::BitmapRepeat:
    case swf::FillType::BitmapClamp:
    case swf::FillType::BitmapRepeatNonSmoothed:
    case swf::FillType::BitmapClampNonSmoothed: {
      const Surface* bitmap = nullptr;
      if (options.bitmap_lookup) {
        bitmap = options.bitmap_lookup(style.bitmap_id);
      }
      if (bitmap == nullptr || bitmap->empty()) {
        // Missing art stays loud: magenta marks the gap in rendered output.
        return Rgba8{255, 0, 255, 255};
      }
      return sampleBitmapFill(style, point, *bitmap);
    }
  }
  return kTransparent;
}

class Rasterizer {
 public:
  Rasterizer(Surface& target, const Mat2D& to_pixels, float pixels_per_twip,
             const RasterOptions& options)
      : target_(target),
        to_pixels_(to_pixels),
        pixels_per_twip_(pixels_per_twip),
        options_(options),
        coverage_(static_cast<std::size_t>(target.width()), 0.0f) {}

  void drawFills(const FlattenedShape& shape) {
    for (const auto& path : shape.fills) {
      drawFill(path);
    }
  }

  void drawStrokes(const FlattenedShape& shape) {
    for (const auto& path : shape.strokes) {
      drawStroke(path);
    }
  }

 private:
  void appendEdges(const std::vector<SubPath>& subpaths, std::vector<Segment>& edges) const {
    for (const auto& subpath : subpaths) {
      if (subpath.points.size() < 2) {
        continue;
      }
      for (std::size_t i = 1; i < subpath.points.size(); ++i) {
        edges.push_back(
            Segment{to_pixels_.apply(subpath.points[i - 1]), to_pixels_.apply(subpath.points[i])});
      }
      // Fills are implicitly closed.
      edges.push_back(Segment{to_pixels_.apply(subpath.points.back()),
                              to_pixels_.apply(subpath.points.front())});
    }
  }

  /// A scanline/edge intersection with the direction the edge runs, so fills
  /// can use the non-zero winding rule SWF shapes are authored with.
  struct Crossing {
    float x{0.0f};
    int dir{1};
  };

  void collectCrossings(const std::vector<Segment>& edges, float y,
                        std::vector<Crossing>& crossings) const {
    crossings.clear();
    for (const auto& edge : edges) {
      const float y0 = edge.a.y;
      const float y1 = edge.b.y;
      if (y0 == y1) {
        continue;
      }
      const float low = std::min(y0, y1);
      const float high = std::max(y0, y1);
      if (y < low || y >= high) {
        continue;
      }
      const float t = (y - y0) / (y1 - y0);
      crossings.push_back(Crossing{edge.a.x + t * (edge.b.x - edge.a.x), y1 > y0 ? 1 : -1});
    }
    std::sort(crossings.begin(), crossings.end(),
              [](const Crossing& a, const Crossing& b) { return a.x < b.x; });
  }

  /// Even-odd crossings, for convex stroke pieces where both rules agree.
  void collectCrossingsEvenOdd(const std::vector<Segment>& edges, float y,
                               std::vector<float>& crossings) const {
    std::vector<Crossing> directed;
    collectCrossings(edges, y, directed);
    crossings.clear();
    crossings.reserve(directed.size());
    for (const Crossing& crossing : directed) {
      crossings.push_back(crossing.x);
    }
  }

  void addSpan(std::vector<float>& coverage, float xa, float xb, float weight) const {
    const float left = std::max(xa, 0.0f);
    const float right = std::min(xb, static_cast<float>(target_.width()));
    if (right <= left) {
      return;
    }
    const int first = static_cast<int>(std::floor(left));
    const int last = std::min(target_.width() - 1, static_cast<int>(std::ceil(right)) - 1);
    for (int x = first; x <= last; ++x) {
      const float overlap = std::min(right, static_cast<float>(x + 1)) -
                            std::max(left, static_cast<float>(x));
      if (overlap > 0.0f) {
        coverage[static_cast<std::size_t>(x)] += overlap * weight;
      }
    }
  }

  void blendRow(int y, const swf::FillStyle& style) {
    const auto inverse = to_pixels_.inverse();
    if (!inverse) {
      return;
    }
    for (int x = 0; x < target_.width(); ++x) {
      float coverage = coverage_[static_cast<std::size_t>(x)];
      if (coverage <= 0.0f) {
        continue;
      }
      coverage = std::min(coverage, 1.0f);
      if (!options_.antialias) {
        coverage = coverage >= 0.5f ? 1.0f : 0.0f;
        if (coverage <= 0.0f) {
          continue;
        }
      }
      const Vec2 shape_point = inverse->apply(
          Vec2{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f});
      Rgba8 color = evaluateFill(style, shape_point, options_);
      if (coverage < 1.0f) {
        color.a = static_cast<std::uint8_t>(
            std::clamp(static_cast<float>(color.a) * coverage + 0.5f, 0.0f, 255.0f));
      }
      if (color.a > 0) {
        target_.blendPixel(x, y, color);
      }
    }
  }

  void drawFill(const FillPath& path) {
    std::vector<Segment> edges;
    appendEdges(path.subpaths, edges);
    if (edges.empty()) {
      return;
    }

    float min_y = edges.front().a.y;
    float max_y = edges.front().a.y;
    for (const auto& edge : edges) {
      min_y = std::min({min_y, edge.a.y, edge.b.y});
      max_y = std::max({max_y, edge.a.y, edge.b.y});
    }
    const int y_start = std::max(0, static_cast<int>(std::floor(min_y)));
    const int y_end = std::min(target_.height() - 1, static_cast<int>(std::ceil(max_y)));

    const unsigned samples = options_.antialias ? std::max(1u, options_.vertical_samples) : 1u;
    const float weight = 1.0f / static_cast<float>(samples);
    std::vector<Crossing> crossings;

    for (int y = y_start; y <= y_end; ++y) {
      std::fill(coverage_.begin(), coverage_.end(), 0.0f);
      for (unsigned sample = 0; sample < samples; ++sample) {
        const float sy = static_cast<float>(y) + (static_cast<float>(sample) + 0.5f) / samples;
        collectCrossings(edges, sy, crossings);
        if (path.even_odd) {
          // Flash fills DefineShape..DefineShape3 shapes even-odd: a hole is the
          // same outline wound any way, so every second crossing closes a span.
          for (std::size_t i = 0; i + 1 < crossings.size(); i += 2) {
            addSpan(coverage_, crossings[i].x, crossings[i + 1].x, weight);
          }
        } else {
          // DefineShape4 with UsesFillWindingRule: overlaps stay filled.
          int winding = 0;
          float span_start = 0.0f;
          for (const Crossing& crossing : crossings) {
            const int previous = winding;
            winding += crossing.dir;
            if (previous == 0 && winding != 0) {
              span_start = crossing.x;
            } else if (previous != 0 && winding == 0) {
              addSpan(coverage_, span_start, crossing.x, weight);
            }
          }
        }
      }
      blendRow(y, path.style);
    }
  }

  /// Strokes are the union of one quad per segment plus a disc at each vertex,
  /// accumulated with clamping so overlapping pieces do not cancel out.
  void drawStroke(const StrokePath& path) {
    const float half_width = std::max(0.5f, static_cast<float>(path.style.width) *
                                                pixels_per_twip_ * 0.5f);
    if (path.style.width == 0) {
      return;
    }

    std::vector<std::vector<Segment>> pieces;
    for (const auto& subpath : path.subpaths) {
      const auto& points = subpath.points;
      if (points.size() < 2) {
        continue;
      }
      std::vector<Vec2> pixels;
      pixels.reserve(points.size());
      for (const auto& point : points) {
        pixels.push_back(to_pixels_.apply(point));
      }

      const std::size_t segment_count =
          subpath.closed ? points.size() : points.size() - 1;
      for (std::size_t i = 0; i < segment_count; ++i) {
        const Vec2 a = pixels[i];
        const Vec2 b = pixels[(i + 1) % pixels.size()];
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float length = std::hypot(dx, dy);
        if (length <= 0.0f) {
          continue;
        }
        const float nx = -dy / length * half_width;
        const float ny = dx / length * half_width;
        pieces.push_back({Segment{{a.x + nx, a.y + ny}, {b.x + nx, b.y + ny}},
                          Segment{{b.x + nx, b.y + ny}, {b.x - nx, b.y - ny}},
                          Segment{{b.x - nx, b.y - ny}, {a.x - nx, a.y - ny}},
                          Segment{{a.x - nx, a.y - ny}, {a.x + nx, a.y + ny}}});
      }

      for (const auto& center : pixels) {
        std::vector<Segment> disc;
        Vec2 previous{center.x + half_width, center.y};
        for (int step = 1; step <= 12; ++step) {
          const float angle = static_cast<float>(step) / 12.0f * 2.0f * 3.14159265358979f;
          const Vec2 point{center.x + half_width * std::cos(angle),
                           center.y + half_width * std::sin(angle)};
          disc.push_back(Segment{previous, point});
          previous = point;
        }
        pieces.push_back(std::move(disc));
      }
    }

    if (pieces.empty()) {
      return;
    }

    float min_y = pieces.front().front().a.y;
    float max_y = min_y;
    for (const auto& piece : pieces) {
      for (const auto& edge : piece) {
        min_y = std::min({min_y, edge.a.y, edge.b.y});
        max_y = std::max({max_y, edge.a.y, edge.b.y});
      }
    }
    const int y_start = std::max(0, static_cast<int>(std::floor(min_y)));
    const int y_end = std::min(target_.height() - 1, static_cast<int>(std::ceil(max_y)));

    const unsigned samples = options_.antialias ? std::max(1u, options_.vertical_samples) : 1u;
    const float weight = 1.0f / static_cast<float>(samples);
    std::vector<float> crossings;

    for (int y = y_start; y <= y_end; ++y) {
      std::fill(coverage_.begin(), coverage_.end(), 0.0f);
      for (const auto& piece : pieces) {
        std::vector<float> piece_coverage(coverage_.size(), 0.0f);
        for (unsigned sample = 0; sample < samples; ++sample) {
          const float sy = static_cast<float>(y) + (static_cast<float>(sample) + 0.5f) / samples;
          collectCrossingsEvenOdd(piece, sy, crossings);
          for (std::size_t i = 0; i + 1 < crossings.size(); i += 2) {
            addSpan(piece_coverage, crossings[i], crossings[i + 1], weight);
          }
        }
        for (std::size_t x = 0; x < coverage_.size(); ++x) {
          coverage_[x] = std::min(1.0f, coverage_[x] + piece_coverage[x]);
        }
      }
      blendStrokeRow(y, path.style);
    }
  }

  void blendStrokeRow(int y, const swf::LineStyle& style) {
    const auto inverse = to_pixels_.inverse();
    if (!inverse) {
      return;
    }
    for (int x = 0; x < target_.width(); ++x) {
      float coverage = coverage_[static_cast<std::size_t>(x)];
      if (coverage <= 0.0f) {
        continue;
      }
      coverage = std::min(coverage, 1.0f);
      if (!options_.antialias) {
        coverage = coverage >= 0.5f ? 1.0f : 0.0f;
        if (coverage <= 0.0f) {
          continue;
        }
      }
      const Vec2 shape_point = inverse->apply(
          Vec2{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f});
      Rgba8 color =
          style.fill ? evaluateFill(*style.fill, shape_point, options_) : toRgba8(style.color);
      if (coverage < 1.0f) {
        color.a = static_cast<std::uint8_t>(
            std::clamp(static_cast<float>(color.a) * coverage + 0.5f, 0.0f, 255.0f));
      }
      if (color.a > 0) {
        target_.blendPixel(x, y, color);
      }
    }
  }

  Surface& target_;
  Mat2D to_pixels_;
  float pixels_per_twip_;
  const RasterOptions& options_;
  std::vector<float> coverage_;
};

}  // namespace

std::size_t FlattenedShape::pointCount() const noexcept {
  std::size_t count = 0;
  for (const auto& path : fills) {
    for (const auto& subpath : path.subpaths) {
      count += subpath.points.size();
    }
  }
  for (const auto& path : strokes) {
    for (const auto& subpath : path.subpaths) {
      count += subpath.points.size();
    }
  }
  return count;
}

FlattenedShape flattenShape(const swf::Shape& shape, float tolerance_twips) {
  FlattenedShape out;
  Flattener flattener{out, std::max(0.05f, tolerance_twips)};
  flattener.run(shape);
  return out;
}

std::optional<RasterResult> rasterizeShape(const swf::Shape& shape, const RasterOptions& options,
                                           swf::Diagnostic* diagnostic) {
  if (options.scale <= 0.0f) {
    if (diagnostic != nullptr) {
      *diagnostic = swf::Diagnostic{"raster scale must be positive", 0};
    }
    return std::nullopt;
  }

  const float pixels_per_twip = options.scale / kTwipsPerPixel;
  const swf::Rect bounds = shape.bounds;
  const int width =
      std::max(1, static_cast<int>(std::ceil(static_cast<float>(bounds.width()) * pixels_per_twip)));
  const int height =
      std::max(1, static_cast<int>(std::ceil(static_cast<float>(bounds.height()) * pixels_per_twip)));

  Mat2D to_pixels;
  to_pixels.a = pixels_per_twip;
  to_pixels.d = pixels_per_twip;
  to_pixels.tx = -static_cast<float>(bounds.xmin) * pixels_per_twip;
  to_pixels.ty = -static_cast<float>(bounds.ymin) * pixels_per_twip;

  Surface surface{width, height, options.background};
  // Flatness follows the render scale the way lyon's 0.1 px tolerance does in
  // Ruffle, so a zoomed-in shape keeps its curves smooth.
  const float flatten_tolerance = std::clamp(0.1f / pixels_per_twip, 0.25f, 20.0f);
  const FlattenedShape flattened = flattenShape(shape, flatten_tolerance);

  Rasterizer rasterizer{surface, to_pixels, pixels_per_twip, options};
  if (options.draw_fills) {
    rasterizer.drawFills(flattened);
  }
  if (options.draw_strokes) {
    rasterizer.drawStrokes(flattened);
  }

  RasterResult result;
  result.surface = std::move(surface);
  result.shape_to_surface = to_pixels;
  result.bounds = bounds;
  return result;
}

}  // namespace reflash
