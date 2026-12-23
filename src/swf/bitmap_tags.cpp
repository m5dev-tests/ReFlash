#include "swf/bitmap_tags.h"

#include <algorithm>
#include <cstring>
#include <string>

#include "media/image.h"
#include "swf/inflate.h"

namespace swf {
namespace {

/// Bounds-checked little-endian cursor over a tag payload.
class Cursor {
 public:
  explicit Cursor(std::span<const std::uint8_t> data) : data_(data) {}

  bool readU8(std::uint8_t& out) {
    if (offset_ + 1 > data_.size()) {
      return false;
    }
    out = data_[offset_++];
    return true;
  }

  bool readU16(std::uint16_t& out) {
    if (offset_ + 2 > data_.size()) {
      return false;
    }
    out = static_cast<std::uint16_t>(data_[offset_] | (data_[offset_ + 1] << 8));
    offset_ += 2;
    return true;
  }

  bool readU32(std::uint32_t& out) {
    if (offset_ + 4 > data_.size()) {
      return false;
    }
    out = static_cast<std::uint32_t>(data_[offset_]) |
          (static_cast<std::uint32_t>(data_[offset_ + 1]) << 8) |
          (static_cast<std::uint32_t>(data_[offset_ + 2]) << 16) |
          (static_cast<std::uint32_t>(data_[offset_ + 3]) << 24);
    offset_ += 4;
    return true;
  }

  std::span<const std::uint8_t> rest() const { return data_.subspan(offset_); }
  std::size_t offset() const noexcept { return offset_; }

  void skip(std::size_t bytes) { offset_ = std::min(data_.size(), offset_ + bytes); }

 private:
  std::span<const std::uint8_t> data_;
  std::size_t offset_{0};
};

bool fail(Diagnostic* diagnostic, std::string message, std::size_t offset) {
  if (diagnostic != nullptr) {
    *diagnostic = Diagnostic{std::move(message), offset};
  }
  return false;
}

/// Some SWFs written before SWF 8 prefix JPEG data with a stray
/// 0xFF 0xD9 0xFF 0xD8 ("EOI, SOI") pair; libjpeg rejects that.
std::span<const std::uint8_t> skipErroneousJpegHeader(std::span<const std::uint8_t> data) {
  while (data.size() >= 4 && data[0] == 0xFF && data[1] == 0xD9 && data[2] == 0xFF &&
         data[3] == 0xD8) {
    data = data.subspan(4);
  }
  return data;
}

/// DefineBits stores no SOI of its own when shared JPEGTables are present.
std::vector<std::uint8_t> joinJpegTables(std::span<const std::uint8_t> tables,
                                         std::span<const std::uint8_t> image) {
  image = skipErroneousJpegHeader(image);
  std::vector<std::uint8_t> joined(tables.begin(), tables.end());
  if (image.size() >= 2 && image[0] == 0xFF && image[1] == 0xD8 && !tables.empty()) {
    image = image.subspan(2);  // the tables already start with SOI
  }
  joined.insert(joined.end(), image.begin(), image.end());
  return joined;
}

bool finish(DecodedBitmap& bitmap, reflash::Surface surface, BitmapEncoding encoding,
            Diagnostic* diagnostic) {
  if (surface.empty()) {
    return fail(diagnostic, "bitmap decoded to no pixels", 0);
  }
  bitmap.surface = std::move(surface);
  bitmap.encoding = encoding;
  bool translucent = false;
  for (const std::uint32_t pixel : bitmap.surface.pixels()) {
    if ((pixel >> 24) != 0xFF) {
      translucent = true;
      break;
    }
  }
  bitmap.has_alpha = translucent;
  return true;
}

}  // namespace

bool isBitmapTag(TagCode code) noexcept {
  switch (code) {
    case TagCode::DefineBits:
    case TagCode::JPEGTables:
    case TagCode::DefineBitsJPEG2:
    case TagCode::DefineBitsJPEG3:
    case TagCode::DefineBitsJPEG4:
    case TagCode::DefineBitsLossless:
    case TagCode::DefineBitsLossless2:
      return true;
    default:
      return false;
  }
}

std::optional<std::vector<std::uint8_t>> parseJpegTables(std::span<const std::uint8_t> payload,
                                                         Diagnostic* diagnostic) {
  if (payload.size() < 4) {
    fail(diagnostic, "JPEGTables payload too short", 0);
    return std::nullopt;
  }
  if (reflash::media::sniffFormat(payload) != reflash::media::ImageFormat::Jpeg) {
    fail(diagnostic, "JPEGTables does not start with a JPEG SOI marker", 0);
    return std::nullopt;
  }
  return std::vector<std::uint8_t>(payload.begin(), payload.end());
}

namespace {

/// DefineBitsJPEG3/4: JPEG image plus a zlib-compressed 8-bit alpha channel.
std::optional<DecodedBitmap> decodeJpegWithAlpha(std::uint16_t character_id,
                                                 std::span<const std::uint8_t> image,
                                                 std::span<const std::uint8_t> alpha,
                                                 BitmapEncoding encoding,
                                                 Diagnostic* diagnostic) {
  std::string error;
  auto surface = reflash::media::decodeImage(skipErroneousJpegHeader(image), &error);
  if (!surface) {
    fail(diagnostic, "image decode failed: " + error, 0);
    return std::nullopt;
  }

  // The spec says PNG data in this tag carries its own alpha and has no
  // separate alpha channel.
  DecodedBitmap bitmap;
  bitmap.character_id = character_id;
  if (alpha.empty()) {
    if (!finish(bitmap, std::move(*surface), encoding, diagnostic)) {
      return std::nullopt;
    }
    return bitmap;
  }

  const auto pixels = static_cast<std::size_t>(surface->width()) *
                      static_cast<std::size_t>(surface->height());
  auto alpha_bytes = inflateZlib(alpha, pixels, error);
  if (!alpha_bytes) {
    fail(diagnostic, "alpha channel inflate failed: " + error, 0);
    return std::nullopt;
  }
  if (alpha_bytes->size() < pixels) {
    fail(diagnostic, "alpha channel is shorter than the image", 0);
    return std::nullopt;
  }

  for (int y = 0; y < surface->height(); ++y) {
    for (int x = 0; x < surface->width(); ++x) {
      const auto index = static_cast<std::size_t>(y) * static_cast<std::size_t>(surface->width()) +
                         static_cast<std::size_t>(x);
      const auto colour = surface->getPixel(x, y);  // straight, opaque
      const auto value = static_cast<std::uint32_t>((*alpha_bytes)[index]);
      // JPEG colour is not premultiplied, so multiply by the new alpha here.
      const auto r = static_cast<std::uint32_t>(colour.r) * value / 255u;
      const auto g = static_cast<std::uint32_t>(colour.g) * value / 255u;
      const auto b = static_cast<std::uint32_t>(colour.b) * value / 255u;
      surface->setPremultiplied(x, y, (value << 24) | (b << 16) | (g << 8) | r);
    }
  }

  if (!finish(bitmap, std::move(*surface), encoding, diagnostic)) {
    return std::nullopt;
  }
  return bitmap;
}

/// DefineBitsLossless / DefineBitsLossless2.
std::optional<DecodedBitmap> decodeLossless(bool with_alpha,
                                            std::span<const std::uint8_t> payload,
                                            Diagnostic* diagnostic) {
  Cursor cursor(payload);
  std::uint16_t character_id = 0;
  std::uint8_t format = 0;
  std::uint16_t width = 0;
  std::uint16_t height = 0;
  if (!cursor.readU16(character_id) || !cursor.readU8(format) || !cursor.readU16(width) ||
      !cursor.readU16(height)) {
    fail(diagnostic, "lossless bitmap header is truncated", cursor.offset());
    return std::nullopt;
  }
  if (width == 0 || height == 0) {
    fail(diagnostic, "lossless bitmap has zero size", cursor.offset());
    return std::nullopt;
  }

  std::uint8_t colour_table_size = 0;
  if (format == 3 && !cursor.readU8(colour_table_size)) {
    fail(diagnostic, "lossless colour table size is missing", cursor.offset());
    return std::nullopt;
  }

  const auto channels = (format == 3) ? 1 : (format == 4 ? 2 : 4);
  const auto row_bytes = static_cast<std::size_t>(width) * channels;
  const auto stride = (row_bytes + 3) & ~std::size_t{3};
  const auto colour_entries = format == 3 ? std::size_t{colour_table_size} + 1 : std::size_t{0};
  const auto colour_bytes = colour_entries * (with_alpha ? 4u : 3u);
  const auto expected = colour_bytes + stride * height;

  std::string error;
  auto data = inflateZlib(cursor.rest(), expected, error);
  if (!data) {
    fail(diagnostic, "lossless data inflate failed: " + error, cursor.offset());
    return std::nullopt;
  }
  if (data->size() < expected) {
    fail(diagnostic, "lossless data is shorter than the declared image", cursor.offset());
    return std::nullopt;
  }

  reflash::Surface surface(width, height);
  std::span<const std::uint8_t> table{data->data(), colour_bytes};
  const auto* indices = data->data() + colour_bytes;

  // 5-bit channels are expanded by replicating the high bits into the low ones.
  const auto expand5 = [](std::uint32_t value) {
    return static_cast<std::uint8_t>((value << 3) | (value >> 2));
  };

  for (int y = 0; y < static_cast<int>(height); ++y) {
    const auto* row = indices + static_cast<std::size_t>(y) * stride;
    for (int x = 0; x < static_cast<int>(width); ++x) {
      reflash::Rgba8 colour;
      switch (format) {
        case 3: {
          const auto index = static_cast<std::size_t>(row[x]) * (with_alpha ? 4u : 3u);
          if (index + 2 >= table.size() + 1) {
            colour = reflash::kOpaqueBlack;
            break;
          }
          colour.r = table[index];
          colour.g = table[index + 1];
          colour.b = table[index + 2];
          colour.a = with_alpha ? table[index + 3] : 255;
          break;
        }
        case 4: {
          const auto value = static_cast<std::uint32_t>(row[x * 2]) |
                             (static_cast<std::uint32_t>(row[x * 2 + 1]) << 8);
          colour.r = expand5((value >> 10) & 0x1F);
          colour.g = expand5((value >> 5) & 0x1F);
          colour.b = expand5(value & 0x1F);
          colour.a = 255;
          break;
        }
        default: {
          // PIX24 is four bytes wide; ARGB keeps alpha first.
          const auto* pixel = row + static_cast<std::size_t>(x) * 4;
          if (with_alpha) {
            // "The RGB data must already be multiplied by the alpha channel."
            surface.setPremultiplied(x, y, (static_cast<std::uint32_t>(pixel[0]) << 24) |
                                              (static_cast<std::uint32_t>(pixel[3]) << 16) |
                                              (static_cast<std::uint32_t>(pixel[2]) << 8) |
                                              static_cast<std::uint32_t>(pixel[1]));
            continue;
          }
          colour.r = pixel[0];
          colour.g = pixel[1];
          colour.b = pixel[2];
          colour.a = 255;
          break;
        }
      }
      surface.setPixel(x, y, colour);
    }
  }

  DecodedBitmap bitmap;
  bitmap.character_id = character_id;
  if (!finish(bitmap, std::move(surface), format == 3 ? BitmapEncoding::LosslessColormapped
                                                     : (with_alpha ? BitmapEncoding::LosslessRgba
                                                                   : BitmapEncoding::LosslessRgb),
              diagnostic)) {
    return std::nullopt;
  }
  return bitmap;
}

}  // namespace

std::optional<DecodedBitmap> parseBitmapTag(TagCode code, std::span<const std::uint8_t> payload,
                                            std::span<const std::uint8_t> jpeg_tables,
                                            Diagnostic* diagnostic) {
  Cursor cursor(payload);
  std::uint16_t character_id = 0;

  switch (code) {
    case TagCode::DefineBits: {
      if (!cursor.readU16(character_id)) {
        fail(diagnostic, "DefineBits header is truncated", 0);
        return std::nullopt;
      }
      if (jpeg_tables.empty()) {
        fail(diagnostic, "DefineBits needs a JPEGTables tag and the movie has none", 0);
        return std::nullopt;
      }
      // Some encoders write a complete JPEG here, others only the scan data and
      // rely on the shared tables: try the self-contained stream first.
      const auto image = skipErroneousJpegHeader(cursor.rest());
      std::string error;
      auto surface = reflash::media::decodeJpeg(image, &error);
      if (!surface && !jpeg_tables.empty()) {
        surface = reflash::media::decodeJpeg(joinJpegTables(jpeg_tables, image), &error);
      }
      if (!surface) {
        fail(diagnostic, "DefineBits JPEG decode failed: " + error, 0);
        return std::nullopt;
      }
      DecodedBitmap bitmap;
      bitmap.character_id = character_id;
      if (!finish(bitmap, std::move(*surface), BitmapEncoding::Jpeg, diagnostic)) {
        return std::nullopt;
      }
      return bitmap;
    }

    case TagCode::DefineBitsJPEG2: {
      if (!cursor.readU16(character_id)) {
        fail(diagnostic, "DefineBitsJPEG2 header is truncated", 0);
        return std::nullopt;
      }
      const auto image = skipErroneousJpegHeader(cursor.rest());
      const auto format = reflash::media::sniffFormat(image);
      std::string error;
      auto surface = reflash::media::decodeImage(image, &error);
      if (!surface) {
        fail(diagnostic, "DefineBitsJPEG2 decode failed: " + error, 0);
        return std::nullopt;
      }
      DecodedBitmap bitmap;
      bitmap.character_id = character_id;
      if (!finish(bitmap, std::move(*surface),
                  format == reflash::media::ImageFormat::Png ? BitmapEncoding::Png : BitmapEncoding::Jpeg,
                  diagnostic)) {
        return std::nullopt;
      }
      return bitmap;
    }

    case TagCode::DefineBitsJPEG3:
    case TagCode::DefineBitsJPEG4: {
      if (!cursor.readU16(character_id)) {
        fail(diagnostic, "JPEG3/4 header is truncated", 0);
        return std::nullopt;
      }
      if (code == TagCode::DefineBitsJPEG4) {
        std::uint16_t deblocking = 0;
        if (!cursor.readU16(deblocking)) {
          fail(diagnostic, "DefineBitsJPEG4 deblocking parameter is missing", cursor.offset());
          return std::nullopt;
        }
      }
      std::uint32_t alpha_offset = 0;
      if (!cursor.readU32(alpha_offset)) {
        fail(diagnostic, "JPEG3/4 alpha data offset is missing", cursor.offset());
        return std::nullopt;
      }
      const auto remaining = cursor.rest();
      if (alpha_offset > remaining.size()) {
        fail(diagnostic, "JPEG3/4 alpha data offset exceeds the payload", cursor.offset());
        return std::nullopt;
      }
      // The JPEG image is complete: its EOI marker ends the stream, so libjpeg
      // tolerates the alpha data that follows it.
      return decodeJpegWithAlpha(character_id, remaining.first(alpha_offset),
                                 remaining.subspan(alpha_offset), BitmapEncoding::Jpeg, diagnostic);
    }

    case TagCode::DefineBitsLossless:
      return decodeLossless(false, payload, diagnostic);
    case TagCode::DefineBitsLossless2:
      return decodeLossless(true, payload, diagnostic);

    default:
      fail(diagnostic, "not a bitmap definition tag", 0);
      return std::nullopt;
  }
}

}  // namespace swf
