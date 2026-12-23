#include "render/surface.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

namespace reflash {
namespace {

constexpr std::uint32_t kMask = 0xFFu;

std::uint8_t clampByte(int value) {
  if (value < 0) {
    return 0;
  }
  if (value > 255) {
    return 255;
  }
  return static_cast<std::uint8_t>(value);
}

std::uint8_t channel(std::uint32_t pixel, unsigned shift) {
  return static_cast<std::uint8_t>((pixel >> shift) & kMask);
}

}  // namespace

Surface::Surface(int width, int height)
    : width_(width > 0 ? width : 0),
      height_(height > 0 ? height : 0),
      stride_(static_cast<std::size_t>(width_)),
      pixels_(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_), 0) {}

Surface::Surface(int width, int height, Rgba8 fill) : Surface(width, height) {
  clear(fill);
}

std::uint32_t* Surface::row(int y) noexcept {
  return pixels_.data() + static_cast<std::size_t>(y) * stride_;
}

const std::uint32_t* Surface::row(int y) const noexcept {
  return pixels_.data() + static_cast<std::size_t>(y) * stride_;
}

void Surface::clear(Rgba8 color) {
  if (pixels_.empty()) {
    return;
  }
  const std::uint32_t pixel = premultiply(color);
  const std::uint64_t pair = (static_cast<std::uint64_t>(pixel) << 32) | pixel;

  auto* bytes = reinterpret_cast<std::uint8_t*>(pixels_.data());
  const std::size_t total = pixels_.size() * sizeof(std::uint32_t);
  std::size_t offset = 0;
  for (; offset + sizeof(pair) <= total; offset += sizeof(pair)) {
    std::memcpy(bytes + offset, &pair, sizeof(pair));
  }
  for (; offset + sizeof(pixel) <= total; offset += sizeof(pixel)) {
    std::memcpy(bytes + offset, &pixel, sizeof(pixel));
  }
}

Rgba8 Surface::getPixel(int x, int y) const {
  return unpremultiply(getPremultiplied(x, y));
}

std::uint32_t Surface::getPremultiplied(int x, int y) const {
  if (!contains(x, y)) {
    return 0;
  }
  return pixels_[static_cast<std::size_t>(y) * stride_ + static_cast<std::size_t>(x)];
}

void Surface::setPixel(int x, int y, Rgba8 color) {
  setPremultiplied(x, y, premultiply(color));
}

void Surface::setPremultiplied(int x, int y, std::uint32_t pixel) {
  if (!contains(x, y)) {
    return;
  }
  pixels_[static_cast<std::size_t>(y) * stride_ + static_cast<std::size_t>(x)] = pixel;
}

void Surface::blendPixel(int x, int y, Rgba8 color) {
  blendPremultiplied(x, y, premultiply(color));
}

void Surface::blendPremultiplied(int x, int y, std::uint32_t source) {
  if (!contains(x, y)) {
    return;
  }
  std::uint32_t& dest = pixels_[static_cast<std::size_t>(y) * stride_ + static_cast<std::size_t>(x)];
  const int inverse_alpha = 255 - static_cast<int>(channel(source, 24));
  if (inverse_alpha == 0) {
    dest = source;
    return;
  }
  if (inverse_alpha == 255) {
    return;
  }
  std::uint32_t out = static_cast<std::uint32_t>(channel(source, 24)) << 24;
  for (unsigned shift = 0; shift < 24; shift += 8) {
    const int scaled = (static_cast<int>(channel(dest, shift)) * inverse_alpha + 127) / 255;
    out |= static_cast<std::uint32_t>(clampByte(static_cast<int>(channel(source, shift)) + scaled))
           << shift;
  }
  dest = out;
}

std::uint32_t Surface::premultiply(Rgba8 color) noexcept {
  const std::uint32_t alpha = color.a;
  const auto scale = [alpha](std::uint8_t value) {
    return static_cast<std::uint32_t>((static_cast<std::uint32_t>(value) * alpha + 127u) / 255u);
  };
  return scale(color.r) | (scale(color.g) << 8) | (scale(color.b) << 16) | (alpha << 24);
}

Rgba8 Surface::unpremultiply(std::uint32_t pixel) noexcept {
  const auto alpha = channel(pixel, 24);
  if (alpha == 0) {
    return Rgba8{0, 0, 0, 0};
  }
  const auto restore = [alpha](std::uint32_t value) {
    const std::uint32_t scaled = (value * 255u + alpha / 2u) / alpha;
    return static_cast<std::uint8_t>(scaled > 255u ? 255u : scaled);
  };
  return Rgba8{restore(channel(pixel, 0)), restore(channel(pixel, 8)), restore(channel(pixel, 16)),
               alpha};
}

bool Surface::writePPM(const std::filesystem::path& path) const {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    return false;
  }
  file << "P6\n" << width_ << ' ' << height_ << "\n255\n";
  std::string row_bytes;
  row_bytes.reserve(static_cast<std::size_t>(width_) * 3);
  for (int y = 0; y < height_; ++y) {
    row_bytes.clear();
    for (int x = 0; x < width_; ++x) {
      const Rgba8 color = getPixel(x, y);
      row_bytes.push_back(static_cast<char>(color.r));
      row_bytes.push_back(static_cast<char>(color.g));
      row_bytes.push_back(static_cast<char>(color.b));
    }
    file.write(row_bytes.data(), static_cast<std::streamsize>(row_bytes.size()));
    if (!file) {
      return false;
    }
  }
  return true;
}

std::optional<Surface> readPPM(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return std::nullopt;
  }

  const auto next_token = [&file]() -> std::string {
    std::string token;
    char c = 0;
    while (file.get(c)) {
      if (c == '#') {
        while (file.get(c) && c != '\n') {
        }
        continue;
      }
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        if (!token.empty()) {
          break;
        }
        continue;
      }
      token.push_back(c);
    }
    return token;
  };

  if (next_token() != "P6") {
    return std::nullopt;
  }
  const std::string width_text = next_token();
  const std::string height_text = next_token();
  const std::string maxval_text = next_token();
  if (width_text.empty() || height_text.empty() || maxval_text != "255") {
    return std::nullopt;
  }

  int width = 0;
  int height = 0;
  try {
    width = std::stoi(width_text);
    height = std::stoi(height_text);
  } catch (...) {
    return std::nullopt;
  }
  if (width <= 0 || height <= 0) {
    return std::nullopt;
  }

  Surface surface{width, height};
  std::vector<char> buffer(static_cast<std::size_t>(width) * 3);
  for (int y = 0; y < height; ++y) {
    if (!file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()))) {
      return std::nullopt;
    }
    for (int x = 0; x < width; ++x) {
      const auto* rgb = reinterpret_cast<const unsigned char*>(buffer.data() + x * 3);
      surface.setPixel(x, y, Rgba8{rgb[0], rgb[1], rgb[2], 255});
    }
  }
  return surface;
}

}  // namespace reflash
