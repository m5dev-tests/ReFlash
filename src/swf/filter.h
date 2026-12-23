#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "swf/shape.h"
#include "swf/types.h"

namespace swf {

/// Filter ids as stored in a FILTERLIST (SWF v19, "Filter ID").
enum class FilterKind : std::uint8_t {
  DropShadow = 0,
  Blur = 1,
  Glow = 2,
  Bevel = 3,
  GradientGlow = 4,
  Convolution = 5,
  ColorMatrix = 6,
  GradientBevel = 7,
};

inline const char* filterKindName(FilterKind kind) noexcept {
  switch (kind) {
    case FilterKind::DropShadow:
      return "DropShadowFilter";
    case FilterKind::Blur:
      return "BlurFilter";
    case FilterKind::Glow:
      return "GlowFilter";
    case FilterKind::Bevel:
      return "BevelFilter";
    case FilterKind::GradientGlow:
      return "GradientGlowFilter";
    case FilterKind::Convolution:
      return "ConvolutionFilter";
    case FilterKind::ColorMatrix:
      return "ColorMatrixFilter";
    case FilterKind::GradientBevel:
      return "GradientBevelFilter";
  }
  return "UnknownFilter";
}

/// One gradient stop of a gradient glow / gradient bevel filter.
struct FilterGradientRecord {
  Rgba color{};
  std::uint8_t ratio{0};

  friend bool operator==(const FilterGradientRecord&, const FilterGradientRecord&) = default;
};

/// A parsed FILTER record.
///
/// Every filter shares the struct so the renderer can switch on `kind` without
/// a variant visitor; unused members keep their defaults. Distances and blur
/// radii are converted from the file's 16.16 fixed point to SWF pixels
/// (twips / 20) so the renderer never deals in twips.
struct Filter {
  FilterKind kind{FilterKind::DropShadow};

  /// Drop shadow / glow colour, bevel shadow colour.
  Rgba color{0, 0, 0, 255};
  /// Bevel highlight colour.
  Rgba highlight_color{255, 255, 255, 255};

  /// Gaussian blur radii in pixels.
  float blur_x{0.0f};
  float blur_y{0.0f};
  /// Number of blur passes (1..3); 0 in the file means "auto".
  std::uint8_t passes{1};

  /// Direction and distance of the offset, in degrees and pixels.
  float angle{0.0f};
  float distance{0.0f};
  /// Percentage multiplier of the tint (FIXED8, 1.0 == 100%).
  float strength{1.0f};
  float highlight_strength{1.0f};

  bool inner{false};
  bool knockout{false};
  bool composite_source{false};
  bool on_top{false};

  std::vector<FilterGradientRecord> gradient;

  // Convolution filter.
  std::uint8_t matrix_x{0};
  std::uint8_t matrix_y{0};
  float divisor{1.0f};
  float bias{0.0f};
  std::vector<float> kernel;
  bool preserve_alpha{true};
  bool clamp_mode{false};

  /// Colour matrix filter: 4 rows of 5 coefficients (RGBA in, RGBA out plus an
  /// offset column in 0..1 units).
  std::array<float, 20> color_matrix{1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                     0.0f, 1.0f, 0.0f, 0.0f, 0.0f,
                                     0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                     0.0f, 0.0f, 0.0f, 1.0f, 0.0f};

  friend bool operator==(const Filter&, const Filter&) = default;
};

}  // namespace swf
