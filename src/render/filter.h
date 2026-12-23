#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "render/surface.h"
#include "swf/filter.h"

namespace reflash {

/// Per-frame pool of offscreen surfaces.
///
/// Filter passes need several full-size buffers per filtered object. Instead of
/// owning a surface per movie object (which never shrinks), the stage keeps one
/// arena: buffers are handed out as leases, returned on destruction, and reused
/// by the next object that asks for the same size.
class ScratchArena {
 public:
  /// RAII handle: returns its surface to the arena on destruction.
  class Lease {
   public:
    Lease(ScratchArena* arena, Surface* surface) noexcept : arena_(arena), surface_(surface) {}
    ~Lease();
    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;
    Lease(Lease&& other) noexcept : arena_(other.arena_), surface_(other.surface_) {
      other.arena_ = nullptr;
      other.surface_ = nullptr;
    }
    Lease& operator=(Lease&& other) noexcept;

    Surface& operator*() const noexcept { return *surface_; }
    Surface* operator->() const noexcept { return surface_; }
    Surface* get() const noexcept { return surface_; }
    explicit operator bool() const noexcept { return surface_ != nullptr; }

   private:
    ScratchArena* arena_{nullptr};
    Surface* surface_{nullptr};
  };

  /// A transparent surface of exactly `width` x `height`.
  Lease acquire(int width, int height);

  /// Returns every buffer to the pool and clears the in-use count.
  void reset() noexcept;

  /// Buffers currently held by leases.
  std::size_t inUse() const noexcept { return in_use_; }
  /// Largest number of simultaneously leased buffers since construction.
  std::size_t peakBuffers() const noexcept { return peak_; }
  /// Buffers owned by the pool (allocated once, reused after that).
  std::size_t bufferCount() const noexcept { return pool_.size(); }

 private:
  struct Buffer {
    std::unique_ptr<Surface> surface;
    bool in_use{false};
  };

  std::vector<Buffer> pool_;
  std::size_t in_use_{0};
  std::size_t peak_{0};
};

/// Separable box blur approximating a Gaussian of the given radii.
///
/// Premultiplied pixels are blurred channel-wise, which is the correct
/// operation for composited images. `passes` (1..3) box blurs are run per axis;
/// 3 passes approximate a Gaussian closely enough for shadow and glow masks.
void blurSurface(Surface& surface, float radius_x, float radius_y, int passes,
                 ScratchArena& arena);

/// Applies a 4x5 colour matrix to straight (unpremultiplied) colour. The offset
/// column is in 0..1 units, matching Flash's ColorMatrixFilter.
void colorMatrixSurface(Surface& surface, const std::array<float, 20>& matrix);

/// Applies a convolution kernel (Flash ConvolutionFilter semantics: divisor,
/// bias in 0..1, optional alpha preservation and edge clamping).
void convolveSurface(Surface& surface, const swf::Filter& filter, ScratchArena& arena);

/// Outer or inner glow tinted with `filter.color`.
void glowSurface(Surface& surface, const swf::Filter& filter, ScratchArena& arena);

/// Drop shadow offset by `filter.angle`/`filter.distance`, drawn behind the
/// source.
void dropShadowSurface(Surface& surface, const swf::Filter& filter, ScratchArena& arena);

/// Applies a filter list in order. Blur, glow, drop shadow, colour matrix and
/// convolution are implemented; bevel and gradient filters are skipped (their
/// byte layout is parsed so the tag stream stays in sync).
void applyFilters(Surface& surface, std::span<const swf::Filter> filters, ScratchArena& arena);

}  // namespace reflash
