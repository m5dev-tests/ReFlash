#include "media/image.h"

#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <vector>

#include <jpeglib.h>
#include <png.h>

namespace reflash::media {
namespace {

constexpr std::uint8_t kPngSignature[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
constexpr std::uint8_t kGifSignature[6] = {0x47, 0x49, 0x46, 0x38, 0x39, 0x61};

void setError(std::string* error, const char* message) {
  if (error != nullptr) {
    *error = message;
  }
}

/// libjpeg reports errors through a C callback, so the decoder needs a jump
/// target to unwind back into decodeJpeg.
struct JpegErrorManager {
  jpeg_error_mgr base{};
  std::jmp_buf jump{};
  char message[JMSG_LENGTH_MAX]{};
};

void jpegErrorExit(j_common_ptr info) {
  auto* manager = reinterpret_cast<JpegErrorManager*>(info->err);
  (*info->err->format_message)(info, manager->message);
  std::longjmp(manager->jump, 1);
}

}  // namespace

ImageFormat sniffFormat(std::span<const std::uint8_t> data) noexcept {
  if (data.size() >= 2 && data[0] == 0xFF && data[1] == 0xD8) {
    return ImageFormat::Jpeg;
  }
  if (data.size() >= sizeof(kPngSignature) &&
      std::memcmp(data.data(), kPngSignature, sizeof(kPngSignature)) == 0) {
    return ImageFormat::Png;
  }
  if (data.size() >= sizeof(kGifSignature) &&
      std::memcmp(data.data(), kGifSignature, sizeof(kGifSignature)) == 0) {
    return ImageFormat::Gif;
  }
  return ImageFormat::Unknown;
}

std::optional<Surface> decodeJpeg(std::span<const std::uint8_t> data, std::string* error) {
  if (sniffFormat(data) != ImageFormat::Jpeg) {
    setError(error, "not a JPEG stream");
    return std::nullopt;
  }

  jpeg_decompress_struct info{};
  JpegErrorManager manager;
  info.err = jpeg_std_error(&manager.base);
  manager.base.error_exit = jpegErrorExit;

  Surface surface;
  std::vector<std::uint8_t> row;

  if (setjmp(manager.jump) != 0) {
    jpeg_destroy_decompress(&info);
    setError(error, manager.message);
    return std::nullopt;
  }

  jpeg_create_decompress(&info);
  jpeg_mem_src(&info, data.data(), static_cast<unsigned long>(data.size()));
  jpeg_read_header(&info, TRUE);
  info.out_color_space = JCS_RGB;  // libjpeg expands greyscale and converts YCbCr
  jpeg_start_decompress(&info);

  const auto width = static_cast<int>(info.output_width);
  const auto height = static_cast<int>(info.output_height);
  const auto components = static_cast<int>(info.output_components);
  if (width <= 0 || height <= 0) {
    jpeg_destroy_decompress(&info);
    setError(error, "JPEG has no pixels");
    return std::nullopt;
  }

  surface = Surface(width, height);
  row.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(components));
  while (info.output_scanline < info.output_height) {
    JSAMPROW rows[1] = {row.data()};
    jpeg_read_scanlines(&info, rows, 1);
    const int y = static_cast<int>(info.output_scanline) - 1;
    for (int x = 0; x < width; ++x) {
      const auto* pixel = &row[static_cast<std::size_t>(x) * static_cast<std::size_t>(components)];
      const auto r = static_cast<std::uint32_t>(pixel[0]);
      const auto g = static_cast<std::uint32_t>(pixel[components > 1 ? 1 : 0]);
      const auto b = static_cast<std::uint32_t>(pixel[components > 2 ? 2 : 0]);
      // JPEG carries no alpha, so premultiplied == straight with a=0xFF.
      surface.setPremultiplied(x, y, 0xFF000000u | (b << 16) | (g << 8) | r);
    }
  }

  jpeg_finish_decompress(&info);
  jpeg_destroy_decompress(&info);
  return surface;
}

std::optional<Surface> decodePng(std::span<const std::uint8_t> data, std::string* error) {
  if (sniffFormat(data) != ImageFormat::Png) {
    setError(error, "not a PNG stream");
    return std::nullopt;
  }

  // The simplified API handles palettes, 16-bit channels, interlace and tRNS.
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  if (png_image_begin_read_from_memory(&image, data.data(), data.size()) == 0) {
    setError(error, image.message);
    return std::nullopt;
  }

  image.format = PNG_FORMAT_RGBA;
  std::vector<std::uint8_t> pixels(PNG_IMAGE_SIZE(image));
  if (png_image_finish_read(&image, nullptr, pixels.data(), 0, nullptr) == 0) {
    setError(error, image.message);
    png_image_free(&image);
    return std::nullopt;
  }

  const auto width = static_cast<int>(image.width);
  const auto height = static_cast<int>(image.height);
  png_image_free(&image);

  Surface surface(width, height);
  for (int y = 0; y < height; ++y) {
    const auto* source = &pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4];
    for (int x = 0; x < width; ++x) {
      const auto* pixel = &source[static_cast<std::size_t>(x) * 4];
      surface.setPixel(x, y, Rgba8{pixel[0], pixel[1], pixel[2], pixel[3]});
    }
  }
  return surface;
}

std::optional<Surface> decodeImage(std::span<const std::uint8_t> data, std::string* error) {
  switch (sniffFormat(data)) {
    case ImageFormat::Jpeg:
      return decodeJpeg(data, error);
    case ImageFormat::Png:
      return decodePng(data, error);
    case ImageFormat::Gif:
      setError(error, "GIF89a bitmaps are not supported");
      return std::nullopt;
    case ImageFormat::Unknown:
      break;
  }
  setError(error, "unrecognised image format");
  return std::nullopt;
}

}  // namespace reflash::media
