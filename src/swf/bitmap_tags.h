#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "render/surface.h"
#include "swf/tags.h"
#include "swf/types.h"

namespace swf {

/// How a decoded bitmap was stored in the file.
enum class BitmapEncoding {
  Jpeg,
  Png,
  LosslessColormapped,
  LosslessRgb,
  LosslessRgba,
  Unknown,
};

/// A bitmap character decoded to premultiplied RGBA8, ready for rendering.
struct DecodedBitmap {
  std::uint16_t character_id{0};
  reflash::Surface surface;
  BitmapEncoding encoding{BitmapEncoding::Unknown};
  bool has_alpha{false};
};

bool isBitmapTag(TagCode code) noexcept;

/// JPEGTables (tag 8): the shared JPEG stream prefix (SOI + tables, no SOS).
std::optional<std::vector<std::uint8_t>> parseJpegTables(std::span<const std::uint8_t> payload,
                                                         Diagnostic* diagnostic = nullptr);

/// Parses and decodes any bitmap definition tag: DefineBits (6),
/// DefineBitsJPEG2 (21), DefineBitsJPEG3 (35), DefineBitsJPEG4 (90),
/// DefineBitsLossless (20) and DefineBitsLossless2 (36).
///
/// `jpeg_tables` supplies the movie's shared JPEGTables payload for DefineBits;
/// pass an empty span when the movie has none.
std::optional<DecodedBitmap> parseBitmapTag(TagCode code, std::span<const std::uint8_t> payload,
                                            std::span<const std::uint8_t> jpeg_tables = {},
                                            Diagnostic* diagnostic = nullptr);

}  // namespace swf
