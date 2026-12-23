#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace swf {

/// SWF stores geometry in twips: 1 pixel = 20 twips.
inline constexpr float kTwipsPerPixel = 20.0f;

constexpr float twipsToPixels(std::int32_t twips) noexcept {
  return static_cast<float>(twips) / kTwipsPerPixel;
}

/// A SWF RECT: the four edges of a bounding box, in twips.
struct Rect {
  std::int32_t xmin{0};
  std::int32_t xmax{0};
  std::int32_t ymin{0};
  std::int32_t ymax{0};

  constexpr std::int32_t width() const noexcept { return xmax - xmin; }
  constexpr std::int32_t height() const noexcept { return ymax - ymin; }
  constexpr float widthPx() const noexcept { return twipsToPixels(width()); }
  constexpr float heightPx() const noexcept { return twipsToPixels(height()); }

  friend bool operator==(const Rect&, const Rect&) = default;
};

/// Human-readable description of a parse failure.
struct Diagnostic {
  std::string message;
  std::size_t offset{0};
};

}  // namespace swf
