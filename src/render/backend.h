#pragma once

#include <cmath>
#include <cstdint>
#include <optional>
#include <span>

#include "render/surface.h"

namespace reflash {

struct Vec2 {
  float x{0.0f};
  float y{0.0f};

  friend bool operator==(const Vec2&, const Vec2&) = default;
};

/// Affine 2x3 transform:
///
///     | a c tx |     x' = a*x + c*y + tx
///     | b d ty |     y' = b*x + d*y + ty
struct Mat2D {
  float a{1.0f};
  float b{0.0f};
  float c{0.0f};
  float d{1.0f};
  float tx{0.0f};
  float ty{0.0f};

  Vec2 apply(Vec2 point) const noexcept {
    return Vec2{a * point.x + c * point.y + tx, b * point.x + d * point.y + ty};
  }

  float determinant() const noexcept { return a * d - b * c; }

  /// AVM1 scripts can leave NaN in `_x`, `_y` or `_xscale`; the draw walk uses
  /// this to skip such objects. `inverse()` deliberately does not: Flash Player
  /// inverts NaN and infinite matrices instead of treating them as singular
  /// (ruffle-rs/ruffle#25154), so the inverse stays non-finite.
  bool isFinite() const noexcept {
    return std::isfinite(a) && std::isfinite(b) && std::isfinite(c) && std::isfinite(d) &&
           std::isfinite(tx) && std::isfinite(ty);
  }

  std::optional<Mat2D> inverse() const noexcept {
    const float det = determinant();
    if (det == 0.0f) {
      return std::nullopt;
    }
    const float inv = 1.0f / det;
    Mat2D out;
    out.a = d * inv;
    out.b = -b * inv;
    out.c = -c * inv;
    out.d = a * inv;
    out.tx = (c * ty - d * tx) * inv;
    out.ty = (b * tx - a * ty) * inv;
    return out;
  }

  /// Composition: (lhs * rhs) applies rhs first, then lhs.
  Mat2D operator*(const Mat2D& rhs) const noexcept {
    Mat2D out;
    out.a = a * rhs.a + c * rhs.b;
    out.b = b * rhs.a + d * rhs.b;
    out.c = a * rhs.c + c * rhs.d;
    out.d = b * rhs.c + d * rhs.d;
    out.tx = a * rhs.tx + c * rhs.ty + tx;
    out.ty = b * rhs.tx + d * rhs.ty + ty;
    return out;
  }

  static Mat2D identity() noexcept { return Mat2D{}; }

  static Mat2D translation(float tx, float ty) noexcept {
    Mat2D out;
    out.tx = tx;
    out.ty = ty;
    return out;
  }

  static Mat2D scaling(float sx, float sy) noexcept {
    Mat2D out;
    out.a = sx;
    out.d = sy;
    return out;
  }

  static Mat2D rotation(float radians) noexcept {
    const float cosine = std::cos(radians);
    const float sine = std::sin(radians);
    Mat2D out;
    out.a = cosine;
    out.b = sine;
    out.c = -sine;
    out.d = cosine;
    return out;
  }
};

/// SWF blend modes, in the order the format defines them.
enum class BlendMode : std::uint8_t {
  Normal,
  Layer,
  Multiply,
  Screen,
  Lighten,
  Darken,
  Difference,
  Add,
  Subtract,
  Invert,
  Alpha,
  Erase,
  Overlay,
  HardLight,
};

inline const char* blendModeName(BlendMode mode) noexcept {
  switch (mode) {
    case BlendMode::Normal:
      return "normal";
    case BlendMode::Layer:
      return "layer";
    case BlendMode::Multiply:
      return "multiply";
    case BlendMode::Screen:
      return "screen";
    case BlendMode::Lighten:
      return "lighten";
    case BlendMode::Darken:
      return "darken";
    case BlendMode::Difference:
      return "difference";
    case BlendMode::Add:
      return "add";
    case BlendMode::Subtract:
      return "subtract";
    case BlendMode::Invert:
      return "invert";
    case BlendMode::Alpha:
      return "alpha";
    case BlendMode::Erase:
      return "erase";
    case BlendMode::Overlay:
      return "overlay";
    case BlendMode::HardLight:
      return "hardlight";
  }
  return "unknown";
}

/// Flash CXFORM style colour transform applied to straight (unpremultiplied)
/// colour: out = clamp(tex * mul + add). Multiply factors are unitless
/// (1.0 = unchanged); add terms are in 0..255 byte units.
struct ColorTransform {
  float mul_r{1.0f};
  float mul_g{1.0f};
  float mul_b{1.0f};
  float mul_a{1.0f};
  float add_r{0.0f};
  float add_g{0.0f};
  float add_b{0.0f};
  float add_a{0.0f};

  Rgba8 apply(Rgba8 color) const noexcept {
    const auto mix = [](float value, float mul, float add) {
      const float scaled = value * mul + add;
      if (scaled <= 0.0f) {
        return std::uint8_t{0};
      }
      if (scaled >= 255.0f) {
        return std::uint8_t{255};
      }
      return static_cast<std::uint8_t>(scaled + 0.5f);
    };
    return Rgba8{mix(static_cast<float>(color.r), mul_r, add_r),
                 mix(static_cast<float>(color.g), mul_g, add_g),
                 mix(static_cast<float>(color.b), mul_b, add_b),
                 mix(static_cast<float>(color.a), mul_a, add_a)};
  }
  friend bool operator==(const ColorTransform&, const ColorTransform&) = default;
};

struct UvRect {
  float u0{0.0f};
  float v0{0.0f};
  float u1{1.0f};
  float v1{1.0f};
};

/// Handle to a backend-owned texture. Zero means "no texture".
using TextureHandle = std::uint32_t;
inline constexpr TextureHandle kNoTexture = 0;

/// A textured quad: the unit square [0,1]x[0,1] mapped through `transform`,
/// sampled from `uv` of the texture, modulated by `color` and composited with
/// `blend`.
struct DrawItem {
  TextureHandle texture{kNoTexture};
  Mat2D transform{};
  UvRect uv{};
  ColorTransform color{};
  BlendMode blend{BlendMode::Normal};
};

/// Rendering backend interface. Implementations own textures and composite
/// DrawItems; they never expose their internal pixel format.
class Backend {
 public:
  virtual ~Backend() = default;

  /// Prepares to draw into `target`; valid until endFrame().
  virtual void beginFrame(Surface& target) = 0;

  virtual void drawBatch(std::span<const DrawItem> items) = 0;

  /// Uploads a copy of `source`; returns kNoTexture on failure.
  virtual TextureHandle createTexture(const Surface& source) = 0;

  virtual void releaseTexture(TextureHandle texture) = 0;

  virtual void endFrame() = 0;
};

}  // namespace reflash
