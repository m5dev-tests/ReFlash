#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "render/surface.h"

namespace reflash::media {

/// Container formats that SWF bitmap tags can carry.
enum class ImageFormat { Unknown, Jpeg, Png, Gif };

/// Identifies the container by its magic bytes (JPEG SOI, PNG signature, GIF89a).
ImageFormat sniffFormat(std::span<const std::uint8_t> data) noexcept;

/// Decodes a baseline/progressive JPEG into a premultiplied RGBA8 surface.
std::optional<Surface> decodeJpeg(std::span<const std::uint8_t> data, std::string* error = nullptr);

/// Decodes a PNG (any colour type, interlaced or not) into premultiplied RGBA8.
std::optional<Surface> decodePng(std::span<const std::uint8_t> data, std::string* error = nullptr);

/// Sniffs the container and decodes it. GIF89a is recognised but not decoded
/// (SWF only allows non-animated GIFs, which are rare in practice).
std::optional<Surface> decodeImage(std::span<const std::uint8_t> data, std::string* error = nullptr);

}  // namespace reflash::media
