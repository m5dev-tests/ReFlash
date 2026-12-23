#include "render/filter.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace reflash {
namespace {

// Premultiplied pixels are 0xAABBGGRR on little-endian hosts (see Surface).
constexpr int kR = 0;
constexpr int kG = 8;
constexpr int kB = 16;
constexpr int kA = 24;

inline std::uint8_t channel(std::uint32_t pixel, int shift) {
  return static_cast<std::uint8_t>((pixel >> shift) & 0xFFu);
}

inline std::uint32_t pack(std::uint32_t r, std::uint32_t g, std::uint32_t b, std::uint32_t a) {
  return (std::min(a, 255u) << kA) | (std::min(b, 255u) << kB) | (std::min(g, 255u) << kG) |
         std::min(r, 255u);
}

inline std::uint32_t clampChannel(float value) {
  if (value <= 0.0f) {
    return 0;
  }
  if (value >= 255.0f) {
    return 255;
  }
  return static_cast<std::uint32_t>(value + 0.5f);
}

/// Number of pixels a blur pass reaches, capped so a huge radius cannot stall
/// a frame.
int blurRadiusPixels(float radius, int passes) {
  const float per_pass = radius / static_cast<float>(std::max(1, passes));
  return std::clamp(static_cast<int>(std::lround(per_pass)), 0, 128);
}

/// Byte-for-byte copy between equally sized surfaces.
void copyInto(Surface& dst, const Surface& src) {
  std::memcpy(dst.data(), src.data(),
              static_cast<std::size_t>(dst.width()) * dst.height() * sizeof(std::uint32_t));
}

/// Horizontal box blur with a sliding window sum.
void boxBlurHorizontal(const Surface& src, Surface& dst, int radius) {
  const int width = src.width();
  const int height = src.height();
  if (radius <= 0 || width == 0) {
    dst = src;
    return;
  }
  const int window = radius * 2 + 1;
  for (int y = 0; y < height; ++y) {
    const std::uint32_t* in = src.row(y);
    std::uint32_t* out = dst.row(y);
    std::uint64_t sums[4] = {0, 0, 0, 0};
    // Prime the window with clamped edge samples.
    for (int i = -radius; i <= radius; ++i) {
      const std::uint32_t pixel = in[std::clamp(i, 0, width - 1)];
      sums[0] += channel(pixel, kR);
      sums[1] += channel(pixel, kG);
      sums[2] += channel(pixel, kB);
      sums[3] += channel(pixel, kA);
    }
    for (int x = 0; x < width; ++x) {
      out[x] = pack(static_cast<std::uint32_t>(sums[0] / static_cast<std::uint64_t>(window)),
                    static_cast<std::uint32_t>(sums[1] / static_cast<std::uint64_t>(window)),
                    static_cast<std::uint32_t>(sums[2] / static_cast<std::uint64_t>(window)),
                    static_cast<std::uint32_t>(sums[3] / static_cast<std::uint64_t>(window)));
      const std::uint32_t leaving = in[std::clamp(x - radius, 0, width - 1)];
      const std::uint32_t entering = in[std::clamp(x + radius + 1, 0, width - 1)];
      sums[0] += channel(entering, kR) - channel(leaving, kR);
      sums[1] += channel(entering, kG) - channel(leaving, kG);
      sums[2] += channel(entering, kB) - channel(leaving, kB);
      sums[3] += channel(entering, kA) - channel(leaving, kA);
    }
  }
}

/// Vertical box blur with a sliding window sum.
void boxBlurVertical(const Surface& src, Surface& dst, int radius) {
  const int width = src.width();
  const int height = src.height();
  if (radius <= 0 || height == 0) {
    dst = src;
    return;
  }
  const int window = radius * 2 + 1;
  for (int x = 0; x < width; ++x) {
    std::uint64_t sums[4] = {0, 0, 0, 0};
    for (int i = -radius; i <= radius; ++i) {
      const std::uint32_t pixel = src.row(std::clamp(i, 0, height - 1))[x];
      sums[0] += channel(pixel, kR);
      sums[1] += channel(pixel, kG);
      sums[2] += channel(pixel, kB);
      sums[3] += channel(pixel, kA);
    }
    for (int y = 0; y < height; ++y) {
      dst.row(y)[x] =
          pack(static_cast<std::uint32_t>(sums[0] / static_cast<std::uint64_t>(window)),
               static_cast<std::uint32_t>(sums[1] / static_cast<std::uint64_t>(window)),
               static_cast<std::uint32_t>(sums[2] / static_cast<std::uint64_t>(window)),
               static_cast<std::uint32_t>(sums[3] / static_cast<std::uint64_t>(window)));
      const std::uint32_t leaving = src.row(std::clamp(y - radius, 0, height - 1))[x];
      const std::uint32_t entering = src.row(std::clamp(y + radius + 1, 0, height - 1))[x];
      sums[0] += channel(entering, kR) - channel(leaving, kR);
      sums[1] += channel(entering, kG) - channel(leaving, kG);
      sums[2] += channel(entering, kB) - channel(leaving, kB);
      sums[3] += channel(entering, kA) - channel(leaving, kA);
    }
  }
}

/// Tinted copy of `mask`'s alpha: premultiplied colour with coverage taken from
/// the mask and `strength` scaling both colour and alpha.
void tintMask(const Surface& mask, Surface& out, swf::Rgba color, float strength,
              float alpha_scale) {
  out.clear(kTransparent);
  const float gain = std::max(0.0f, strength) * std::max(0.0f, alpha_scale);
  for (int y = 0; y < mask.height(); ++y) {
    const std::uint32_t* in = mask.row(y);
    std::uint32_t* dst = out.row(y);
    for (int x = 0; x < mask.width(); ++x) {
      const std::uint32_t coverage = channel(in[x], kA);
      if (coverage == 0) {
        continue;
      }
      const float scale = static_cast<float>(coverage) / 255.0f * gain;
      dst[x] = pack(clampChannel(static_cast<float>(color.r) * scale),
                    clampChannel(static_cast<float>(color.g) * scale),
                    clampChannel(static_cast<float>(color.b) * scale),
                    clampChannel(static_cast<float>(color.a) * scale));
    }
  }
}

/// Copies only the alpha channel of `src` into a black premultiplied surface.
void alphaMaskOf(const Surface& src, Surface& mask) {
  mask.clear(kTransparent);
  for (int y = 0; y < src.height(); ++y) {
    const std::uint32_t* in = src.row(y);
    std::uint32_t* out = mask.row(y);
    for (int x = 0; x < src.width(); ++x) {
      out[x] = static_cast<std::uint32_t>(channel(in[x], kA)) << kA;
    }
  }
}

/// Composites `layer` under `surface` (surface over layer, in premultiplied
/// space). `knockout` keeps only the layer where the surface was opaque.
void compositeBehind(Surface& surface, const Surface& layer, bool knockout) {
  for (int y = 0; y < surface.height(); ++y) {
    std::uint32_t* dst = surface.row(y);
    const std::uint32_t* src = layer.row(y);
    for (int x = 0; x < surface.width(); ++x) {
      const std::uint32_t top = dst[x];
      const std::uint32_t bottom = src[x];
      const std::uint32_t top_alpha = channel(top, kA);
      if (knockout && top_alpha > 0) {
        // Knockout removes the object, leaving the shadow/glow in its place.
        dst[x] = pack(0, 0, 0, 0);
        continue;
      }
      const std::uint32_t inverse = 255u - top_alpha;
      const auto add = [inverse](std::uint32_t a, std::uint32_t b) {
        return std::min(255u, a + b * inverse / 255u);
      };
      dst[x] = pack(add(channel(top, kR), channel(bottom, kR)),
                    add(channel(top, kG), channel(bottom, kG)),
                    add(channel(top, kB), channel(bottom, kB)),
                    add(top_alpha, channel(bottom, kA)));
    }
  }
}

/// Composites `layer` over `surface` (layer on top), used by inner glows.
void compositeOver(Surface& surface, const Surface& layer, bool clip_to_alpha) {
  for (int y = 0; y < surface.height(); ++y) {
    std::uint32_t* dst = surface.row(y);
    const std::uint32_t* src = layer.row(y);
    for (int x = 0; x < surface.width(); ++x) {
      const std::uint32_t top = src[x];
      const std::uint32_t top_alpha = channel(top, kA);
      if (top_alpha == 0) {
        continue;
      }
      const std::uint32_t bottom = dst[x];
      const std::uint32_t bottom_alpha = channel(bottom, kA);
      if (clip_to_alpha && bottom_alpha == 0) {
        continue;
      }
      const std::uint32_t inverse = 255u - top_alpha;
      const auto add = [inverse](std::uint32_t a, std::uint32_t b) {
        return std::min(255u, a + b * inverse / 255u);
      };
      dst[x] = pack(add(channel(top, kR), channel(bottom, kR)),
                    add(channel(top, kG), channel(bottom, kG)),
                    add(channel(top, kB), channel(bottom, kB)),
                    add(top_alpha, bottom_alpha));
    }
  }
}

/// Copies `src` into `dst` shifted by (dx, dy), clipping to dst.
void blitOffset(Surface& dst, const Surface& src, int dx, int dy) {
  dst.clear(kTransparent);
  for (int y = 0; y < src.height(); ++y) {
    const int target_y = y + dy;
    if (target_y < 0 || target_y >= dst.height()) {
      continue;
    }
    const std::uint32_t* in = src.row(y);
    std::uint32_t* out = dst.row(target_y);
    for (int x = 0; x < src.width(); ++x) {
      const int target_x = x + dx;
      if (target_x < 0 || target_x >= dst.width()) {
        continue;
      }
      out[target_x] = in[x];
    }
  }
}

}  // namespace

// --- ScratchArena ----------------------------------------------------------

ScratchArena::Lease::~Lease() {
  if (arena_ == nullptr || surface_ == nullptr) {
    return;
  }
  for (auto& buffer : arena_->pool_) {
    if (buffer.surface.get() == surface_) {
      buffer.in_use = false;
      break;
    }
  }
  if (arena_->in_use_ > 0) {
    --arena_->in_use_;
  }
}

ScratchArena::Lease& ScratchArena::Lease::operator=(Lease&& other) noexcept {
  if (this != &other) {
    this->~Lease();
    arena_ = other.arena_;
    surface_ = other.surface_;
    other.arena_ = nullptr;
    other.surface_ = nullptr;
  }
  return *this;
}

ScratchArena::Lease ScratchArena::acquire(int width, int height) {
  width = std::max(1, width);
  height = std::max(1, height);
  for (auto& buffer : pool_) {
    if (buffer.in_use || buffer.surface == nullptr) {
      continue;
    }
    if (buffer.surface->width() != width || buffer.surface->height() != height) {
      buffer.surface = std::make_unique<Surface>(width, height, kTransparent);
    } else {
      buffer.surface->clear(kTransparent);
    }
    buffer.in_use = true;
    ++in_use_;
    peak_ = std::max(peak_, in_use_);
    return Lease{this, buffer.surface.get()};
  }
  Buffer buffer;
  buffer.surface = std::make_unique<Surface>(width, height, kTransparent);
  buffer.in_use = true;
  pool_.push_back(std::move(buffer));
  ++in_use_;
  peak_ = std::max(peak_, in_use_);
  return Lease{this, pool_.back().surface.get()};
}

void ScratchArena::reset() noexcept {
  for (auto& buffer : pool_) {
    buffer.in_use = false;
  }
  in_use_ = 0;
}

// --- filters ---------------------------------------------------------------

void blurSurface(Surface& surface, float radius_x, float radius_y, int passes,
                 ScratchArena& arena) {
  const int pass_count = std::clamp(passes, 1, 3);
  const int rx = blurRadiusPixels(radius_x, pass_count);
  const int ry = blurRadiusPixels(radius_y, pass_count);
  if (rx == 0 && ry == 0) {
    return;
  }
  auto scratch = arena.acquire(surface.width(), surface.height());
  for (int pass = 0; pass < pass_count; ++pass) {
    if (rx > 0) {
      boxBlurHorizontal(surface, *scratch, rx);
      copyInto(surface, *scratch);
    }
    if (ry > 0) {
      boxBlurVertical(surface, *scratch, ry);
      copyInto(surface, *scratch);
    }
  }
}

void colorMatrixSurface(Surface& surface, const std::array<float, 20>& matrix) {
  for (int y = 0; y < surface.height(); ++y) {
    std::uint32_t* row = surface.row(y);
    for (int x = 0; x < surface.width(); ++x) {
      const std::uint32_t pixel = row[x];
      const std::uint32_t alpha = channel(pixel, kA);
      // Straight colour in 0..1 (unpremultiplied), which is what Flash's matrix
      // definition and its 0..1 offset column assume.
      const float inv_alpha = alpha == 0 ? 0.0f : 1.0f / static_cast<float>(alpha);
      const float in[4] = {static_cast<float>(channel(pixel, kR)) * inv_alpha,
                           static_cast<float>(channel(pixel, kG)) * inv_alpha,
                           static_cast<float>(channel(pixel, kB)) * inv_alpha,
                           static_cast<float>(alpha) / 255.0f};
      float out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
      for (int r = 0; r < 4; ++r) {
        float value = matrix[static_cast<std::size_t>(r * 5 + 4)];
        for (int c = 0; c < 4; ++c) {
          value += matrix[static_cast<std::size_t>(r * 5 + c)] * in[c];
        }
        out[r] = std::clamp(value, 0.0f, 1.0f);
      }
      const float alpha_out = out[3] * 255.0f;
      row[x] = pack(clampChannel(out[0] * alpha_out), clampChannel(out[1] * alpha_out),
                    clampChannel(out[2] * alpha_out), clampChannel(alpha_out));
    }
  }
}

void convolveSurface(Surface& surface, const swf::Filter& filter, ScratchArena& arena) {
  const int mx = filter.matrix_x;
  const int my = filter.matrix_y;
  if (mx <= 0 || my <= 0 ||
      filter.kernel.size() < static_cast<std::size_t>(mx) * static_cast<std::size_t>(my)) {
    return;
  }
  const float divisor = filter.divisor == 0.0f ? 1.0f : filter.divisor;
  const int half_x = mx / 2;
  const int half_y = my / 2;
  auto scratch = arena.acquire(surface.width(), surface.height());
  copyInto(*scratch, surface);

  for (int y = 0; y < surface.height(); ++y) {
    std::uint32_t* out_row = surface.row(y);
    for (int x = 0; x < surface.width(); ++x) {
      const std::uint32_t centre = scratch->getPremultiplied(x, y);
      const std::uint32_t centre_alpha = channel(centre, kA);
      float accum[3] = {0.0f, 0.0f, 0.0f};
      float alpha_accum = 0.0f;
      for (int ky = 0; ky < my; ++ky) {
        const int sy = y + ky - half_y;
        for (int kx = 0; kx < mx; ++kx) {
          const int sx = x + kx - half_x;
          const float weight = filter.kernel[static_cast<std::size_t>(ky * mx + kx)];
          std::uint32_t sample = 0;
          if (filter.clamp_mode) {
            sample = scratch->getPremultiplied(std::clamp(sx, 0, surface.width() - 1),
                                               std::clamp(sy, 0, surface.height() - 1));
          } else if (sx >= 0 && sy >= 0 && sx < surface.width() && sy < surface.height()) {
            sample = scratch->getPremultiplied(sx, sy);
          }
          const std::uint32_t sample_alpha = channel(sample, kA);
          const float sample_inv =
              sample_alpha == 0 ? 0.0f : 255.0f / static_cast<float>(sample_alpha);
          accum[0] += weight * static_cast<float>(channel(sample, kR)) * sample_inv;
          accum[1] += weight * static_cast<float>(channel(sample, kG)) * sample_inv;
          accum[2] += weight * static_cast<float>(channel(sample, kB)) * sample_inv;
          alpha_accum += weight * static_cast<float>(sample_alpha);
        }
      }
      float straight[3] = {accum[0] / divisor + filter.bias, accum[1] / divisor + filter.bias,
                           accum[2] / divisor + filter.bias};
      for (float& value : straight) {
        value = std::clamp(value, 0.0f, 255.0f);
      }
      const float alpha_out =
          filter.preserve_alpha
              ? static_cast<float>(centre_alpha)
              : std::clamp(alpha_accum / divisor + filter.bias * 255.0f, 0.0f, 255.0f);
      out_row[x] = pack(clampChannel(straight[0] * alpha_out / 255.0f),
                        clampChannel(straight[1] * alpha_out / 255.0f),
                        clampChannel(straight[2] * alpha_out / 255.0f),
                        clampChannel(alpha_out));
    }
  }
}

void glowSurface(Surface& surface, const swf::Filter& filter, ScratchArena& arena) {
  auto mask = arena.acquire(surface.width(), surface.height());
  alphaMaskOf(surface, *mask);
  blurSurface(*mask, filter.blur_x, filter.blur_y, filter.passes, arena);

  auto tinted = arena.acquire(surface.width(), surface.height());
  tintMask(*mask, *tinted, filter.color, filter.strength, 1.0f);

  if (filter.inner) {
    // Inner glow: keep the tint only inside the object's own coverage.
    auto inner = arena.acquire(surface.width(), surface.height());
    for (int y = 0; y < surface.height(); ++y) {
      const std::uint32_t* src = surface.row(y);
      const std::uint32_t* glow = tinted->row(y);
      std::uint32_t* out = inner->row(y);
      for (int x = 0; x < surface.width(); ++x) {
        const std::uint32_t coverage = channel(src[x], kA);
        const std::uint32_t glow_pixel = glow[x];
        const std::uint32_t glow_alpha = channel(glow_pixel, kA);
        if (coverage == 0 || glow_alpha == 0) {
          out[x] = 0;
          continue;
        }
        // Inside the shape the blurred mask is nearly opaque; the glow shows up
        // where it is not, i.e. near the edges.
        const std::uint32_t edge = 255u - std::min<std::uint32_t>(glow_alpha, 255u);
        const std::uint32_t scaled = glow_alpha * edge / 255u;
        out[x] = pack(channel(glow_pixel, kR) * edge / 255u,
                      channel(glow_pixel, kG) * edge / 255u,
                      channel(glow_pixel, kB) * edge / 255u,
                      std::min<std::uint32_t>(scaled, coverage));
      }
    }
    compositeOver(surface, *inner, true);
    return;
  }
  compositeBehind(surface, *tinted, filter.knockout);
}

void dropShadowSurface(Surface& surface, const swf::Filter& filter, ScratchArena& arena) {
  auto mask = arena.acquire(surface.width(), surface.height());
  alphaMaskOf(surface, *mask);
  blurSurface(*mask, filter.blur_x, filter.blur_y, filter.passes, arena);

  auto tinted = arena.acquire(surface.width(), surface.height());
  tintMask(*mask, *tinted, filter.color, filter.strength, 1.0f);

  const float radians = filter.angle * 3.14159265358979323846f / 180.0f;
  const int dx = static_cast<int>(std::lround(std::cos(radians) * filter.distance));
  const int dy = static_cast<int>(std::lround(std::sin(radians) * filter.distance));

  auto shifted = arena.acquire(surface.width(), surface.height());
  blitOffset(*shifted, *tinted, dx, dy);

  if (filter.inner) {
    compositeOver(surface, *shifted, true);
    return;
  }
  compositeBehind(surface, *shifted, filter.knockout);
}

void applyFilters(Surface& surface, std::span<const swf::Filter> filters, ScratchArena& arena) {
  for (const auto& filter : filters) {
    switch (filter.kind) {
      case swf::FilterKind::Blur:
        blurSurface(surface, filter.blur_x, filter.blur_y, filter.passes, arena);
        break;
      case swf::FilterKind::ColorMatrix:
        colorMatrixSurface(surface, filter.color_matrix);
        break;
      case swf::FilterKind::Convolution:
        convolveSurface(surface, filter, arena);
        break;
      case swf::FilterKind::Glow:
        glowSurface(surface, filter, arena);
        break;
      case swf::FilterKind::DropShadow:
        dropShadowSurface(surface, filter, arena);
        break;
      case swf::FilterKind::Bevel:
      case swf::FilterKind::GradientGlow:
      case swf::FilterKind::GradientBevel:
        // Parsed so the tag stream stays aligned; not rendered yet.
        break;
    }
  }
}

}  // namespace reflash
