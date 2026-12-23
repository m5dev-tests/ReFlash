#pragma once

// CXFORM / CXFORMWITHALPHA. Colour transforms are shared by display tags,
// button records and the renderer, so they live in their own header.

namespace swf {

struct Cxform {
  bool has_multiply{false};
  bool has_add{false};
  bool has_alpha{false};
  float mul_r{1.0f};
  float mul_g{1.0f};
  float mul_b{1.0f};
  float mul_a{1.0f};
  float add_r{0.0f};
  float add_g{0.0f};
  float add_b{0.0f};
  float add_a{0.0f};

  friend bool operator==(const Cxform&, const Cxform&) = default;
};

}  // namespace swf
