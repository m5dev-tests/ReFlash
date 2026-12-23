#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <vector>

namespace reflash {

/// Straight (non-premultiplied) 8-bit colour, the unit used at API boundaries.
struct Rgba8 {
  std::uint8_t r{0};
  std::uint8_t g{0};
  std::uint8_t b{0};
  std::uint8_t a{0};

  friend bool operator==(const Rgba8&, const Rgba8&) = default;
};

inline constexpr Rgba8 kTransparent{0, 0, 0, 0};
inline constexpr Rgba8 kOpaqueBlack{0, 0, 0, 255};
inline constexpr Rgba8 kOpaqueWhite{255, 255, 255, 255};

/// A 32-bit pixel surface.
///
/// Storage convention: every pixel is a single std::uint32_t holding
/// **premultiplied** RGBA8, laid out as 0xAABBGGRR so that a little-endian
/// machine sees the bytes r, g, b, a in memory order. Premultiplied storage is
/// used because Porter-Duff over is then a plain add/multiply per channel, with
/// no division and no colour fringing at partially covered edges.
///
/// Public accessors speak straight (non-premultiplied) colour: Rgba8 in,
/// Rgba8 out. Anything that already holds premultiplied data (the rasterizer,
/// texture sampling) uses the *Premultiplied entry points.
class Surface {
 public:
  Surface() = default;
  Surface(int width, int height);
  Surface(int width, int height, Rgba8 fill);

  int width() const noexcept { return width_; }
  int height() const noexcept { return height_; }
  /// Pixels per row; currently always equal to width (no row padding).
  std::size_t stride() const noexcept { return stride_; }
  bool empty() const noexcept { return pixels_.empty(); }
  std::size_t pixelCount() const noexcept { return pixels_.size(); }

  std::uint32_t* data() noexcept { return pixels_.data(); }
  const std::uint32_t* data() const noexcept { return pixels_.data(); }

  std::uint32_t* row(int y) noexcept;
  const std::uint32_t* row(int y) const noexcept;

  std::span<const std::uint32_t> pixels() const noexcept { return pixels_; }

  bool contains(int x, int y) const noexcept {
    return x >= 0 && y >= 0 && x < width_ && y < height_;
  }

  /// Fills every pixel; uses 64-bit stores when the buffer is contiguous.
  void clear(Rgba8 color);

  Rgba8 getPixel(int x, int y) const;
  std::uint32_t getPremultiplied(int x, int y) const;

  /// Overwrites a pixel (no blending).
  void setPixel(int x, int y, Rgba8 color);
  void setPremultiplied(int x, int y, std::uint32_t pixel);

  /// Porter-Duff source-over with straight input colour.
  void blendPixel(int x, int y, Rgba8 color);
  /// Porter-Duff source-over with an already premultiplied source.
  void blendPremultiplied(int x, int y, std::uint32_t pixel);

  /// Writes a binary P6 PPM. The file holds straight RGB; alpha is dropped, so
  /// transparent pixels appear as their unpremultiplied colour (usually black).
  bool writePPM(const std::filesystem::path& path) const;

  static std::uint32_t premultiply(Rgba8 color) noexcept;
  static Rgba8 unpremultiply(std::uint32_t pixel) noexcept;

 private:
  int width_{0};
  int height_{0};
  std::size_t stride_{0};
  std::vector<std::uint32_t> pixels_;
};

/// Reads a binary P6 PPM (maxval 255) into an opaque surface. Provided for
/// tests and golden-image inspection; alpha is set to 255.
std::optional<Surface> readPPM(const std::filesystem::path& path);

}  // namespace reflash
