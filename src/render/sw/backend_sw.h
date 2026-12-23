#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "render/backend.h"
#include "render/surface.h"

namespace reflash {

/// CPU rasterizing backend.
///
/// Each DrawItem maps the unit square through its Mat2D and inverse-maps every
/// covered pixel centre back into local space, so rotation and shear work
/// without extra edge equations. Texture sampling is configurable; colour
/// transforms are applied per pixel on straight colour, then the result is
/// premultiplied and composited with the requested blend mode.
class BackendSW final : public Backend {
 public:
  enum class Sampling : std::uint8_t { Nearest, Bilinear };

  explicit BackendSW(Sampling sampling = Sampling::Bilinear) : sampling_(sampling) {}

  void beginFrame(Surface& target) override;
  void drawBatch(std::span<const DrawItem> items) override;
  TextureHandle createTexture(const Surface& source) override;
  void releaseTexture(TextureHandle texture) override;
  void endFrame() override;

  const Surface* target() const noexcept { return target_; }
  Sampling sampling() const noexcept { return sampling_; }
  void setSampling(Sampling sampling) noexcept { sampling_ = sampling; }
  std::size_t textureCount() const noexcept { return textures_.size(); }
  const Surface* texture(TextureHandle handle) const noexcept;

 private:
  struct Entry {
    TextureHandle handle{kNoTexture};
    Surface image;
  };

  void drawItem(const DrawItem& item);
  Rgba8 sample(const Surface& texture, float u, float v) const;

  Sampling sampling_{Sampling::Bilinear};
  Surface* target_{nullptr};
  std::vector<Entry> textures_{};
  TextureHandle next_handle_{1};
};

}  // namespace reflash
