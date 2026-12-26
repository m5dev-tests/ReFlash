#include "render/sw/backend_sw.h"

#include <algorithm>
#include <cmath>

namespace reflash {
namespace {

struct Premul {
  float r{0.0f};
  float g{0.0f};
  float b{0.0f};
  float a{0.0f};
};

Premul decode(std::uint32_t pixel) {
  constexpr float kScale = 1.0f / 255.0f;
  return Premul{static_cast<float>(pixel & 0xFFu) * kScale,
                static_cast<float>((pixel >> 8) & 0xFFu) * kScale,
                static_cast<float>((pixel >> 16) & 0xFFu) * kScale,
                static_cast<float>((pixel >> 24) & 0xFFu) * kScale};
}

std::uint8_t toByte(float value) {
  const float scaled = value * 255.0f + 0.5f;
  if (scaled <= 0.0f) {
    return 0;
  }
  if (scaled >= 255.0f) {
    return 255;
  }
  return static_cast<std::uint8_t>(scaled);
}

/// Packs a premultiplied colour, enforcing the premultiplied invariant
/// `r, g, b <= a` the way Ruffle's blend shader does
/// (render/src/shader/blend.wgsl, MIT OR Apache-2.0). Additive and custom
/// blends can hand back channels above alpha; storing those makes the next
/// `Surface::unpremultiply` divide out of range and smears the sprite during
/// fades instead of merely brightening it.
std::uint32_t encode(const Premul& color) {
  const std::uint8_t alpha = toByte(color.a);
  const auto channel = [alpha](float value) {
    const std::uint8_t byte = toByte(value);
    return byte < alpha ? byte : alpha;
  };
  return static_cast<std::uint32_t>(channel(color.r)) |
         (static_cast<std::uint32_t>(channel(color.g)) << 8) |
         (static_cast<std::uint32_t>(channel(color.b)) << 16) |
         (static_cast<std::uint32_t>(alpha) << 24);
}

/// Separable blend function on straight (unpremultiplied) channels.
float blendChannel(BlendMode mode, float source, float backdrop) {
  switch (mode) {
    case BlendMode::Multiply:
      return source * backdrop;
    case BlendMode::Screen:
      return source + backdrop - source * backdrop;
    case BlendMode::Lighten:
      return std::max(source, backdrop);
    case BlendMode::Darken:
      return std::min(source, backdrop);
    case BlendMode::Difference:
      return std::fabs(source - backdrop);
    case BlendMode::Add:
      return std::min(1.0f, source + backdrop);
    case BlendMode::Subtract:
      return std::max(0.0f, backdrop - source);
    case BlendMode::Invert:
      return 1.0f - backdrop;
    case BlendMode::Overlay:
      return backdrop < 0.5f ? 2.0f * source * backdrop
                             : 1.0f - 2.0f * (1.0f - source) * (1.0f - backdrop);
    case BlendMode::HardLight:
      return source < 0.5f ? 2.0f * source * backdrop
                           : 1.0f - 2.0f * (1.0f - source) * (1.0f - backdrop);
    case BlendMode::Normal:
    case BlendMode::Layer:
    case BlendMode::Alpha:
    case BlendMode::Erase:
      break;
  }
  return source;
}

/// Composites straight source colour over a premultiplied destination pixel.
///
/// Layer and Alpha need an isolated group / alpha-only pass that a single-pass
/// backend cannot express, so both behave like Normal here. Erase keeps the
/// backdrop colour and scales it by the inverse source alpha.
std::uint32_t composite(std::uint32_t destination, float sr, float sg, float sb, float sa,
                        BlendMode mode) {
  const Premul dest = decode(destination);
  if (sa <= 0.0f) {
    return destination;
  }

  if (mode == BlendMode::Erase) {
    const float keep = 1.0f - sa;
    return encode(Premul{dest.r * keep, dest.g * keep, dest.b * keep, dest.a * keep});
  }

  const float inverse_dest_alpha = 1.0f - dest.a;
  const float straight_r = dest.a > 0.0f ? dest.r / dest.a : 0.0f;
  const float straight_g = dest.a > 0.0f ? dest.g / dest.a : 0.0f;
  const float straight_b = dest.a > 0.0f ? dest.b / dest.a : 0.0f;

  const float blended_r = blendChannel(mode, sr, straight_r);
  const float blended_g = blendChannel(mode, sg, straight_g);
  const float blended_b = blendChannel(mode, sb, straight_b);

  const float source_weight = sa * dest.a;
  const float source_only = sa * inverse_dest_alpha;
  const float dest_only = (1.0f - sa) * dest.a;

  return encode(Premul{source_weight * blended_r + source_only * sr + dest_only * straight_r,
                       source_weight * blended_g + source_only * sg + dest_only * straight_g,
                       source_weight * blended_b + source_only * sb + dest_only * straight_b,
                       sa + dest.a * (1.0f - sa)});
}

int clampIndex(int value, int limit) {
  return std::clamp(value, 0, limit - 1);
}

/// Blends two premultiplied pixel values channel by channel.
std::uint32_t lerpPremultiplied(std::uint32_t p00, std::uint32_t p10, std::uint32_t p01,
                                std::uint32_t p11, float fx, float fy) {
  const auto lerp = [&](unsigned shift) {
    const auto channel = [shift](std::uint32_t pixel) {
      return static_cast<float>((pixel >> shift) & 0xFFu);
    };
    const float top = channel(p00) + (channel(p10) - channel(p00)) * fx;
    const float bottom = channel(p01) + (channel(p11) - channel(p01)) * fx;
    return toByte((top + (bottom - top) * fy) / 255.0f);
  };
  return static_cast<std::uint32_t>(lerp(0)) | (static_cast<std::uint32_t>(lerp(8)) << 8) |
         (static_cast<std::uint32_t>(lerp(16)) << 16) |
         (static_cast<std::uint32_t>(lerp(24)) << 24);
}

}  // namespace

void BackendSW::beginFrame(Surface& target) {
  target_ = &target;
}

void BackendSW::endFrame() {
  target_ = nullptr;
}

TextureHandle BackendSW::createTexture(const Surface& source) {
  if (source.empty()) {
    return kNoTexture;
  }
  const TextureHandle handle = next_handle_++;
  textures_.push_back(Entry{handle, source});
  return handle;
}

void BackendSW::releaseTexture(TextureHandle handle) {
  textures_.erase(std::remove_if(textures_.begin(), textures_.end(),
                                 [handle](const Entry& entry) { return entry.handle == handle; }),
                  textures_.end());
}

const Surface* BackendSW::texture(TextureHandle handle) const noexcept {
  for (const auto& entry : textures_) {
    if (entry.handle == handle) {
      return &entry.image;
    }
  }
  return nullptr;
}

Rgba8 BackendSW::sample(const Surface& texture, float u, float v) const {
  // UVs can leave the quad through rounding; clamping keeps the bilinear
  // neighbourhood inside the texture instead of stretching an edge row.
  u = std::clamp(u, 0.0f, 1.0f);
  v = std::clamp(v, 0.0f, 1.0f);
  const float fx = u * static_cast<float>(texture.width()) - 0.5f;
  const float fy = v * static_cast<float>(texture.height()) - 0.5f;

  if (sampling_ == Sampling::Nearest) {
    const int x = clampIndex(static_cast<int>(std::lround(fx)), texture.width());
    const int y = clampIndex(static_cast<int>(std::lround(fy)), texture.height());
    return texture.getPixel(x, y);
  }

  const int x0 = static_cast<int>(std::floor(fx));
  const int y0 = static_cast<int>(std::floor(fy));
  const float tx = fx - static_cast<float>(x0);
  const float ty = fy - static_cast<float>(y0);

  const int xa = clampIndex(x0, texture.width());
  const int xb = clampIndex(x0 + 1, texture.width());
  const int ya = clampIndex(y0, texture.height());
  const int yb = clampIndex(y0 + 1, texture.height());

  const std::uint32_t blended =
      lerpPremultiplied(texture.getPremultiplied(xa, ya), texture.getPremultiplied(xb, ya),
                        texture.getPremultiplied(xa, yb), texture.getPremultiplied(xb, yb), tx, ty);
  return Surface::unpremultiply(blended);
}

void BackendSW::drawBatch(std::span<const DrawItem> items) {
  for (const auto& item : items) {
    drawItem(item);
  }
}

void BackendSW::drawItem(const DrawItem& item) {
  if (target_ == nullptr || item.texture == kNoTexture) {
    return;
  }
  const Surface* source = texture(item.texture);
  if (source == nullptr) {
    return;
  }
  const auto inverse = item.transform.inverse();
  if (!inverse) {
    return;
  }

  const Vec2 corners[4] = {item.transform.apply(Vec2{0.0f, 0.0f}),
                           item.transform.apply(Vec2{1.0f, 0.0f}),
                           item.transform.apply(Vec2{1.0f, 1.0f}),
                           item.transform.apply(Vec2{0.0f, 1.0f})};
  float min_x = corners[0].x;
  float max_x = corners[0].x;
  float min_y = corners[0].y;
  float max_y = corners[0].y;
  for (const auto& corner : corners) {
    min_x = std::min(min_x, corner.x);
    max_x = std::max(max_x, corner.x);
    min_y = std::min(min_y, corner.y);
    max_y = std::max(max_y, corner.y);
  }

  const int x_start = std::max(0, static_cast<int>(std::floor(min_x)));
  const int x_end = std::min(target_->width() - 1, static_cast<int>(std::ceil(max_x)));
  const int y_start = std::max(0, static_cast<int>(std::floor(min_y)));
  const int y_end = std::min(target_->height() - 1, static_cast<int>(std::ceil(max_y)));

  for (int y = y_start; y <= y_end; ++y) {
    for (int x = x_start; x <= x_end; ++x) {
      const Vec2 local =
          inverse->apply(Vec2{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f});
      if (local.x < 0.0f || local.x > 1.0f || local.y < 0.0f || local.y > 1.0f) {
        continue;
      }
      const float u = item.uv.u0 + local.x * (item.uv.u1 - item.uv.u0);
      const float v = item.uv.v0 + local.y * (item.uv.v1 - item.uv.v0);

      const Rgba8 texel = item.color.apply(sample(*source, u, v));
      constexpr float kScale = 1.0f / 255.0f;
      const std::uint32_t result =
          composite(target_->getPremultiplied(x, y), static_cast<float>(texel.r) * kScale,
                    static_cast<float>(texel.g) * kScale, static_cast<float>(texel.b) * kScale,
                    static_cast<float>(texel.a) * kScale, item.blend);
      target_->setPremultiplied(x, y, result);
    }
  }
}

}  // namespace reflash
