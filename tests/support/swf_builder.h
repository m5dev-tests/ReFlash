#pragma once

// Shared SWF writer helpers for tests: bit-level records (RECT/MATRIX/CXFORM),
// tag framing and a handful of display-list tag builders.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "swf/display_tags.h"
#include "swf/filter.h"
#include "swf/shape.h"
#include "swf/tags.h"
#include "swf/types.h"

namespace reflash::test {

/// Minimal MSB-first bit writer used to synthesise SWF structures.
class BitWriter {
 public:
  void ub(unsigned count, std::uint32_t value) {
    for (unsigned i = 0; i < count; ++i) {
      if (bit_ % 8 == 0) {
        data_.push_back(0);
      }
      if ((value >> (count - 1 - i)) & 1u) {
        data_.back() |= static_cast<std::uint8_t>(0x80u >> (bit_ % 8));
      }
      ++bit_;
    }
  }

  void sb(unsigned count, std::int32_t value) {
    if (count == 0) {
      return;
    }
    const std::uint32_t mask =
        count >= 32 ? 0xFFFFFFFFu : ((std::uint32_t{1} << count) - 1);
    ub(count, static_cast<std::uint32_t>(value) & mask);
  }

  void u8(std::uint8_t value) {
    align();
    data_.push_back(value);
    bit_ = data_.size() * 8;
  }

  void u16(std::uint16_t value) {
    u8(static_cast<std::uint8_t>(value & 0xFFu));
    u8(static_cast<std::uint8_t>(value >> 8));
  }

  void u32(std::uint32_t value) {
    u16(static_cast<std::uint16_t>(value & 0xFFFFu));
    u16(static_cast<std::uint16_t>(value >> 16));
  }

  void rgba(swf::Rgba color) {
    u8(color.r);
    u8(color.g);
    u8(color.b);
    u8(color.a);
  }

  void append(std::span<const std::uint8_t> bytes) {
    align();
    data_.insert(data_.end(), bytes.begin(), bytes.end());
    bit_ = data_.size() * 8;
  }

  void rect(const swf::Rect& rect) {
    const unsigned nbits =
        std::max({requiredBits(rect.xmin), requiredBits(rect.xmax), requiredBits(rect.ymin),
                  requiredBits(rect.ymax), 1u});
    ub(5, nbits);
    sb(nbits, rect.xmin);
    sb(nbits, rect.xmax);
    sb(nbits, rect.ymin);
    sb(nbits, rect.ymax);
    align();
  }

  /// MATRIX record; identity fields are omitted exactly like a compiler would.
  void matrix(const swf::Matrix& matrix) {
    const auto scale_x = fixed16(matrix.scale_x);
    const auto scale_y = fixed16(matrix.scale_y);
    const auto skew0 = fixed16(matrix.rotate_skew0);
    const auto skew1 = fixed16(matrix.rotate_skew1);
    const bool has_scale = scale_x != 0x10000 || scale_y != 0x10000;
    ub(1, has_scale ? 1u : 0u);
    if (has_scale) {
      const unsigned nbits =
          std::max({requiredBits(scale_x), requiredBits(scale_y), 1u});
      ub(5, nbits);
      sb(nbits, scale_x);
      sb(nbits, scale_y);
    }
    const bool has_rotate = skew0 != 0 || skew1 != 0;
    ub(1, has_rotate ? 1u : 0u);
    if (has_rotate) {
      const unsigned nbits = std::max({requiredBits(skew0), requiredBits(skew1), 1u});
      ub(5, nbits);
      sb(nbits, skew0);
      sb(nbits, skew1);
    }
    const unsigned ntranslate = std::max(
        {requiredBits(matrix.translate_x), requiredBits(matrix.translate_y), 1u});
    ub(5, ntranslate);
    sb(ntranslate, matrix.translate_x);
    sb(ntranslate, matrix.translate_y);
  }

  /// CXFORM (RGB) or CXFORMWITHALPHA record.
  void cxform(const swf::Cxform& cxform, bool with_alpha) {
    const std::int32_t mul[4] = {fixed8(cxform.mul_r), fixed8(cxform.mul_g),
                                 fixed8(cxform.mul_b), fixed8(cxform.mul_a)};
    const auto round = [](float value) {
      return static_cast<std::int32_t>(std::lround(static_cast<double>(value)));
    };
    const std::int32_t add[4] = {round(cxform.add_r), round(cxform.add_g),
                                 round(cxform.add_b), round(cxform.add_a)};
    ub(1, cxform.has_add ? 1u : 0u);
    ub(1, cxform.has_multiply ? 1u : 0u);
    const unsigned channels = with_alpha ? 4u : 3u;
    unsigned nbits = 1;
    if (cxform.has_multiply) {
      for (unsigned i = 0; i < channels; ++i) {
        nbits = std::max(nbits, requiredBits(mul[i]));
      }
    }
    if (cxform.has_add) {
      for (unsigned i = 0; i < channels; ++i) {
        nbits = std::max(nbits, requiredBits(add[i]));
      }
    }
    ub(4, std::min(nbits, 15u));
    const unsigned width = std::min(nbits, 15u);
    if (cxform.has_multiply) {
      for (unsigned i = 0; i < channels; ++i) {
        sb(width, mul[i]);
      }
    }
    if (cxform.has_add) {
      for (unsigned i = 0; i < channels; ++i) {
        sb(width, add[i]);
      }
    }
  }

  void align() {
    if (bit_ % 8 != 0) {
      bit_ = ((bit_ + 7) / 8) * 8;
    }
  }

  const std::vector<std::uint8_t>& data() const { return data_; }
  std::vector<std::uint8_t> take() {
    align();
    return std::move(data_);
  }

  static std::int32_t fixed16(float value) {
    return static_cast<std::int32_t>(std::lround(static_cast<double>(value) * 65536.0));
  }
  static std::int32_t fixed8(float value) {
    return static_cast<std::int32_t>(std::lround(static_cast<double>(value) * 256.0));
  }
  static unsigned requiredBits(std::int32_t value) {
    for (unsigned bits = 1; bits < 32; ++bits) {
      const auto limit = std::int64_t{1} << (bits - 1);
      if (value >= -limit && value <= limit - 1) {
        return bits;
      }
    }
    return 32;
  }

 private:
  std::vector<std::uint8_t> data_;
  std::size_t bit_{0};
};

inline void appendTag(std::vector<std::uint8_t>& out, swf::TagCode code,
                      std::span<const std::uint8_t> payload) {
  const auto id = static_cast<std::uint16_t>(static_cast<std::uint16_t>(code) << 6);
  // Reserving up front also keeps GCC 14 from guessing a zero-sized region here.
  out.reserve(out.size() + payload.size() + (payload.size() < 0x3F ? 2 : 6));
  if (payload.size() < 0x3F) {
    out.push_back(static_cast<std::uint8_t>(id | static_cast<std::uint16_t>(payload.size())));
    out.push_back(static_cast<std::uint8_t>(id >> 8));
  } else {
    out.push_back(static_cast<std::uint8_t>(id | 0x3F));
    out.push_back(static_cast<std::uint8_t>(id >> 8));
    out.push_back(static_cast<std::uint8_t>(payload.size() & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((payload.size() >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((payload.size() >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((payload.size() >> 24) & 0xFFu));
  }
  out.insert(out.end(), payload.begin(), payload.end());
}

/// Assembles an uncompressed (FWS) movie from a tag list.
inline std::vector<std::uint8_t> buildMovie(const swf::Rect& stage, float frame_rate,
                                            std::uint16_t frame_count,
                                            const std::vector<std::uint8_t>& tags,
                                            std::uint8_t version = 10) {
  BitWriter body;
  body.rect(stage);
  body.u16(static_cast<std::uint16_t>(std::lround(frame_rate * 256.0f)));
  body.u16(frame_count);
  body.append(tags);
  auto bytes = body.take();

  std::vector<std::uint8_t> out{'F', 'W', 'S', version};
  const auto total = static_cast<std::uint32_t>(bytes.size() + 8);
  out.push_back(static_cast<std::uint8_t>(total & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((total >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((total >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((total >> 24) & 0xFFu));
  out.insert(out.end(), bytes.begin(), bytes.end());
  return out;
}

// --- display tag builders --------------------------------------------------

inline std::vector<std::uint8_t> tagSetBackground(swf::Rgb color) {
  std::vector<std::uint8_t> tags;
  const std::uint8_t payload[3] = {color.r, color.g, color.b};
  appendTag(tags, swf::TagCode::SetBackgroundColor, payload);
  return tags;
}

inline std::vector<std::uint8_t> tagShowFrame() {
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::ShowFrame, {});
  return tags;
}

inline std::vector<std::uint8_t> tagFrameLabel(std::string_view label, bool anchor = false) {
  BitWriter writer;
  writer.append(std::span<const std::uint8_t>{
      reinterpret_cast<const std::uint8_t*>(label.data()), label.size()});
  writer.u8(0);  // terminating NUL
  writer.u8(anchor ? 1 : 0);
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::FrameLabel, writer.data());
  return tags;
}

/// DefineShape3 drawing a filled rectangle with one solid style, no stroke.
inline std::vector<std::uint8_t> tagDefineShapeRect(std::uint16_t character_id,
                                                    const swf::Rect& bounds,
                                                    swf::Rgba fill) {
  BitWriter writer;
  writer.u16(character_id);
  writer.rect(bounds);

  writer.u8(1);  // FillStyleCount
  writer.u8(static_cast<std::uint8_t>(swf::FillType::Solid));
  writer.rgba(fill);
  writer.u8(0);  // LineStyleCount
  writer.ub(4, 1);  // NumFillBits
  writer.ub(4, 0);  // NumLineBits

  // StyleChangeRecord: move to (xmin, ymin) and select fill style 1.
  writer.ub(1, 0);  // TypeFlag: non-edge
  writer.ub(1, 0);  // StateNewStyles
  writer.ub(1, 0);  // StateLineStyle
  writer.ub(1, 0);  // StateFillStyle1
  writer.ub(1, 1);  // StateFillStyle0
  writer.ub(1, 1);  // StateMoveTo
  const unsigned move_bits =
      std::max({BitWriter::requiredBits(bounds.xmin), BitWriter::requiredBits(bounds.ymin), 1u});
  writer.ub(5, move_bits);
  writer.sb(move_bits, bounds.xmin);
  writer.sb(move_bits, bounds.ymin);
  writer.ub(1, 1);  // FillStyle0 = 1

  const auto edge = [&writer](std::int32_t dx, std::int32_t dy) {
    const unsigned bits =
        std::max({BitWriter::requiredBits(dx), BitWriter::requiredBits(dy), 1u}) - 2;
    writer.ub(1, 1);              // TypeFlag: edge
    writer.ub(1, 1);              // StraightFlag
    writer.ub(4, bits);           // NumBits - 2
    writer.ub(1, 1);              // GeneralLineFlag
    writer.sb(bits + 2, dx);
    writer.sb(bits + 2, dy);
  };
  const auto w = bounds.width();
  const auto h = bounds.height();
  edge(w, 0);
  edge(0, h);
  edge(-w, 0);
  edge(0, -h);

  writer.ub(1, 0);  // EndShapeRecord
  writer.ub(5, 0);
  writer.align();

  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::DefineShape3, writer.data());
  return tags;
}

/// Fields shared by PlaceObject2 and PlaceObject3 test cases.
struct PlaceSpec {
  std::uint16_t depth{1};
  std::uint16_t character_id{0};
  bool move{false};
  std::optional<swf::Matrix> matrix;
  std::optional<swf::Cxform> cxform;
  std::optional<std::string> name;
  std::optional<std::uint16_t> clip_depth;
  std::optional<std::uint8_t> blend_mode;
  std::optional<bool> visible;
  /// Raw FILTERLIST bytes (count byte + records), for PlaceObject3.
  std::optional<std::vector<std::uint8_t>> filter_list = std::nullopt;
  /// Optional CLIPACTIONRECORD block (flags byte + records + trailing zero).
  std::optional<std::vector<std::uint8_t>> clip_actions = std::nullopt;
};

// --- FILTERLIST builders ---------------------------------------------------

inline void appendFixed16(BitWriter& writer, float value) {
  writer.u32(static_cast<std::uint32_t>(BitWriter::fixed16(value)));
}

inline void appendFixed8(BitWriter& writer, std::uint16_t value) {
  writer.u16(value);
}

/// One DropShadowFilter record (23 bytes) with the given colour and offsets.
inline std::vector<std::uint8_t> filterDropShadow(swf::Rgba color, float blur_x, float blur_y,
                                                  float angle, float distance, float strength,
                                                  std::uint8_t passes = 1, bool inner = false,
                                                  bool knockout = false) {
  std::vector<std::uint8_t> out{static_cast<std::uint8_t>(swf::FilterKind::DropShadow)};
  BitWriter writer;
  writer.rgba(color);
  appendFixed16(writer, blur_x);
  appendFixed16(writer, blur_y);
  appendFixed16(writer, angle);
  appendFixed16(writer, distance);
  appendFixed8(writer, static_cast<std::uint16_t>(BitWriter::fixed8(strength)));
  std::uint8_t flags = static_cast<std::uint8_t>(passes & 0x1Fu);
  if (inner) {
    flags |= 0x80u;
  }
  if (knockout) {
    flags |= 0x40u;
  }
  writer.u8(flags);
  out.insert(out.end(), writer.data().begin(), writer.data().end());
  return out;
}

/// One BlurFilter record (9 bytes).
inline std::vector<std::uint8_t> filterBlur(float blur_x, float blur_y,
                                            std::uint8_t passes = 1) {
  std::vector<std::uint8_t> out{static_cast<std::uint8_t>(swf::FilterKind::Blur)};
  BitWriter writer;
  appendFixed16(writer, blur_x);
  appendFixed16(writer, blur_y);
  writer.u8(static_cast<std::uint8_t>(passes & 0x1Fu));
  out.insert(out.end(), writer.data().begin(), writer.data().end());
  return out;
}

/// One GlowFilter record (15 bytes).
inline std::vector<std::uint8_t> filterGlow(swf::Rgba color, float blur_x, float blur_y,
                                            float strength, std::uint8_t passes = 1,
                                            bool inner = false) {
  std::vector<std::uint8_t> out{static_cast<std::uint8_t>(swf::FilterKind::Glow)};
  BitWriter writer;
  writer.rgba(color);
  appendFixed16(writer, blur_x);
  appendFixed16(writer, blur_y);
  appendFixed8(writer, static_cast<std::uint16_t>(BitWriter::fixed8(strength)));
  writer.u8(static_cast<std::uint8_t>((passes & 0x1Fu) | (inner ? 0x80u : 0u)));
  out.insert(out.end(), writer.data().begin(), writer.data().end());
  return out;
}

/// One ColorMatrixFilter record (80 bytes: 20 IEEE floats).
inline std::vector<std::uint8_t> filterColorMatrix(const std::array<float, 20>& matrix) {
  std::vector<std::uint8_t> out{static_cast<std::uint8_t>(swf::FilterKind::ColorMatrix)};
  for (const float value : matrix) {
    std::uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    out.push_back(static_cast<std::uint8_t>(bits & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((bits >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((bits >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((bits >> 24) & 0xFFu));
  }
  return out;
}

/// One ConvolutionFilter record with a matrixX*matrixY kernel.
inline std::vector<std::uint8_t> filterConvolution(std::uint8_t matrix_x, std::uint8_t matrix_y,
                                                   float divisor, float bias,
                                                   const std::vector<float>& kernel,
                                                   bool preserve_alpha = true,
                                                   bool clamp = false) {
  std::vector<std::uint8_t> out{static_cast<std::uint8_t>(swf::FilterKind::Convolution)};
  out.push_back(matrix_x);
  out.push_back(matrix_y);
  const auto append_float = [&out](float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    out.push_back(static_cast<std::uint8_t>(bits & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((bits >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((bits >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((bits >> 24) & 0xFFu));
  };
  append_float(divisor);
  append_float(bias);
  out.push_back(static_cast<std::uint8_t>((preserve_alpha ? 0x01u : 0u) | (clamp ? 0x02u : 0u)));
  for (const float value : kernel) {
    append_float(value);
  }
  return out;
}

/// A FILTERLIST: count byte followed by the given records.
inline std::vector<std::uint8_t> filterList(const std::vector<std::vector<std::uint8_t>>& filters) {
  std::vector<std::uint8_t> out;
  out.push_back(static_cast<std::uint8_t>(filters.size()));
  for (const auto& filter : filters) {
    out.insert(out.end(), filter.begin(), filter.end());
  }
  return out;
}

inline std::vector<std::uint8_t> tagPlaceObject2(const PlaceSpec& spec) {
  BitWriter writer;
  std::uint8_t flags = 0;
  const bool has_character = spec.character_id != 0;
  if (spec.move) {
    flags |= 0x01;
  }
  if (has_character) {
    flags |= 0x02;
  }
  if (spec.matrix) {
    flags |= 0x04;
  }
  if (spec.cxform) {
    flags |= 0x08;
  }
  if (spec.name) {
    flags |= 0x20;
  }
  if (spec.clip_depth) {
    flags |= 0x40;
  }
  if (spec.clip_actions) {
    flags |= 0x80;
  }
  writer.u8(flags);
  writer.u16(spec.depth);
  if (has_character) {
    writer.u16(spec.character_id);
  }
  if (spec.matrix) {
    writer.matrix(*spec.matrix);
    writer.align();
  }
  if (spec.cxform) {
    writer.cxform(*spec.cxform, true);
    writer.align();
  }
  if (spec.name) {
    writer.append(std::span<const std::uint8_t>{
        reinterpret_cast<const std::uint8_t*>(spec.name->data()), spec.name->size()});
    writer.u8(0);
  }
  if (spec.clip_depth) {
    writer.u16(*spec.clip_depth);
  }
  if (spec.clip_actions) {
    writer.append(*spec.clip_actions);
  }
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::PlaceObject2, writer.data());
  return tags;
}

inline std::vector<std::uint8_t> tagPlaceObject3(const PlaceSpec& spec) {
  BitWriter writer;
  std::uint8_t flags1 = 0;
  const bool has_character = spec.character_id != 0;
  if (spec.move) {
    flags1 |= 0x01;
  }
  if (has_character) {
    flags1 |= 0x02;
  }
  if (spec.matrix) {
    flags1 |= 0x04;
  }
  if (spec.cxform) {
    flags1 |= 0x08;
  }
  if (spec.name) {
    flags1 |= 0x20;
  }
  if (spec.clip_depth) {
    flags1 |= 0x40;
  }
  std::uint8_t flags2 = 0;
  if (spec.visible) {
    flags2 |= 0x20;
  }
  if (spec.blend_mode) {
    flags2 |= 0x02;
  }
  if (spec.filter_list) {
    flags2 |= 0x01;
  }
  writer.u8(flags1);
  writer.u8(flags2);
  writer.u16(spec.depth);
  if (has_character) {
    writer.u16(spec.character_id);
  }
  if (spec.matrix) {
    writer.matrix(*spec.matrix);
    writer.align();
  }
  if (spec.cxform) {
    writer.cxform(*spec.cxform, true);
    writer.align();
  }
  if (spec.name) {
    writer.append(std::span<const std::uint8_t>{
        reinterpret_cast<const std::uint8_t*>(spec.name->data()), spec.name->size()});
    writer.u8(0);
  }
  if (spec.clip_depth) {
    writer.u16(*spec.clip_depth);
  }
  if (spec.filter_list) {
    writer.append(*spec.filter_list);
  }
  if (spec.blend_mode) {
    writer.u8(*spec.blend_mode);
  }
  if (spec.visible) {
    writer.u8(*spec.visible ? 1 : 0);
  }
  if (spec.clip_actions) {
    writer.append(*spec.clip_actions);
  }
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::PlaceObject3, writer.data());
  return tags;
}

inline std::vector<std::uint8_t> tagRemoveObject2(std::uint16_t depth) {
  BitWriter writer;
  writer.u16(depth);
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::RemoveObject2, writer.data());
  return tags;
}

inline std::vector<std::uint8_t> tagDefineSprite(std::uint16_t sprite_id,
                                                 std::uint16_t frame_count,
                                                 const std::vector<std::uint8_t>& control_tags) {
  std::vector<std::uint8_t> nested = control_tags;
  appendTag(nested, swf::TagCode::End, {});

  BitWriter writer;
  writer.u16(sprite_id);
  writer.u16(frame_count);
  writer.append(nested);
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::DefineSprite, writer.data());
  return tags;
}

/// PlaceObject (tag 4): always carries a character, a matrix and a CXFORM.
inline std::vector<std::uint8_t> tagPlaceObject1(std::uint16_t character_id,
                                                 std::uint16_t depth,
                                                 const swf::Matrix& matrix,
                                                 const swf::Cxform& cxform) {
  BitWriter writer;
  writer.u16(character_id);
  writer.u16(depth);
  writer.matrix(matrix);
  writer.align();
  writer.cxform(cxform, false);
  writer.align();
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::PlaceObject, writer.data());
  return tags;
}

/// RemoveObject (tag 5): carries both a character id and a depth.
inline std::vector<std::uint8_t> tagRemoveObject1(std::uint16_t character_id,
                                                  std::uint16_t depth) {
  BitWriter writer;
  writer.u16(character_id);
  writer.u16(depth);
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::RemoveObject, writer.data());
  return tags;
}

inline std::vector<std::uint8_t> tagSymbolClass(
    const std::vector<std::pair<std::uint16_t, std::string>>& symbols) {
  BitWriter writer;
  writer.u16(static_cast<std::uint16_t>(symbols.size()));
  for (const auto& [id, name] : symbols) {
    writer.u16(id);
    writer.append(std::span<const std::uint8_t>{
        reinterpret_cast<const std::uint8_t*>(name.data()), name.size()});
    writer.u8(0);
  }
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::SymbolClass, writer.data());
  return tags;
}

inline std::vector<std::uint8_t> tagExportAssets(
    const std::vector<std::pair<std::uint16_t, std::string>>& assets) {
  BitWriter writer;
  writer.u16(static_cast<std::uint16_t>(assets.size()));
  for (const auto& [id, name] : assets) {
    writer.u16(id);
    writer.append(std::span<const std::uint8_t>{
        reinterpret_cast<const std::uint8_t*>(name.data()), name.size()});
    writer.u8(0);
  }
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::ExportAssets, writer.data());
  return tags;
}

inline std::vector<std::uint8_t> tagDoAbc2(std::string_view name,
                                           std::span<const std::uint8_t> abc) {
  BitWriter writer;
  writer.u32(0);  // flags
  writer.append(std::span<const std::uint8_t>{
      reinterpret_cast<const std::uint8_t*>(name.data()), name.size()});
  writer.u8(0);
  writer.append(abc);
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::DoABC2, writer.data());
  return tags;
}

// --- sound tag builders ----------------------------------------------------

/// SOUNDINFO flags byte: bit 0 = InPoint, bit 1 = OutPoint, bit 2 = LoopCount.
inline std::vector<std::uint8_t> soundInfoBytes(bool has_in_point, std::uint32_t in_point,
                                                bool has_out_point, std::uint32_t out_point,
                                                std::uint16_t loop_count) {
  BitWriter writer;
  // SOUNDINFO: UB[2] reserved, SyncStop, SyncNoMultiple, HasEnvelope,
  // HasLoops, HasOutPoint, HasInPoint (lowest bit).
  const std::uint8_t flags = static_cast<std::uint8_t>((has_in_point ? 0x01u : 0u) |
                                                      (has_out_point ? 0x02u : 0u) |
                                                      (loop_count > 1 ? 0x04u : 0u));
  writer.u8(flags);
  if (has_in_point) {
    writer.u32(in_point);
  }
  if (has_out_point) {
    writer.u32(out_point);
  }
  if (loop_count > 1) {
    writer.u16(loop_count);
  }
  return writer.data();
}

/// DefineSound (14) with the packed format/rate/size/type byte.
inline std::vector<std::uint8_t> tagDefineSound(std::uint16_t sound_id, std::uint8_t format,
                                                std::uint8_t rate_code, bool is_16_bit,
                                                bool is_stereo, std::uint32_t sample_count,
                                                const std::vector<std::uint8_t>& data) {
  BitWriter writer;
  writer.u16(sound_id);
  writer.u8(static_cast<std::uint8_t>(((format & 0x0Fu) << 4) | ((rate_code & 0x03u) << 2) |
                                      (is_16_bit ? 0x02u : 0u) | (is_stereo ? 0x01u : 0u)));
  writer.u32(sample_count);
  writer.append(data);
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::DefineSound, writer.data());
  return tags;
}

/// StartSound (15).
inline std::vector<std::uint8_t> tagStartSound(std::uint16_t sound_id,
                                               const std::vector<std::uint8_t>& info) {
  BitWriter writer;
  writer.u16(sound_id);
  writer.append(info);
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::StartSound, writer.data());
  return tags;
}

/// DefineButtonSound (17); a sound id of 0 leaves that trigger empty.
inline std::vector<std::uint8_t> tagDefineButtonSound(
    std::uint16_t button_id,
    const std::array<std::pair<std::uint16_t, std::vector<std::uint8_t>>, 4>& triggers) {
  BitWriter writer;
  writer.u16(button_id);
  for (const auto& [sound_id, info] : triggers) {
    writer.u16(sound_id);
    if (sound_id != 0) {
      writer.append(info);
    }
  }
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::DefineButtonSound, writer.data());
  return tags;
}

/// SoundStreamHead2 (45) for MP3 (latency seek) or PCM streams.
inline std::vector<std::uint8_t> tagSoundStreamHead(std::uint8_t format,
                                                    std::uint8_t playback_rate_code,
                                                    std::uint8_t rate_code, bool is_16_bit,
                                                    bool is_stereo, std::uint16_t sample_count,
                                                    std::int16_t latency_seek = 0) {
  BitWriter writer;
  writer.u8(static_cast<std::uint8_t>(playback_rate_code << 2));
  writer.u8(static_cast<std::uint8_t>(((format & 0x0Fu) << 4) | ((rate_code & 0x03u) << 2) |
                                      (is_16_bit ? 0x02u : 0u) | (is_stereo ? 0x01u : 0u)));
  writer.u16(sample_count);
  if (format == 2) {
    writer.u16(static_cast<std::uint16_t>(latency_seek));
  }
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::SoundStreamHead2, writer.data());
  return tags;
}

/// SoundStreamBlock (19).
inline std::vector<std::uint8_t> tagSoundStreamBlock(const std::vector<std::uint8_t>& data) {
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::SoundStreamBlock, data);
  return tags;
}

// --- AVM1 action builders --------------------------------------------------

/// One action with no operand field (opcode only).
inline std::vector<std::uint8_t> actionSimple(std::uint8_t opcode) {
  return {opcode};
}

/// One action with a UI16 payload length.
inline std::vector<std::uint8_t> actionWithPayload(std::uint8_t opcode,
                                                   const std::vector<std::uint8_t>& payload) {
  std::vector<std::uint8_t> out{opcode};
  out.push_back(static_cast<std::uint8_t>(payload.size() & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((payload.size() >> 8) & 0xFFu));
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

/// ActionPush with the given values; strings are type 0, ints type 7.
inline std::vector<std::uint8_t> actionPushStrings(const std::vector<std::string>& values) {
  std::vector<std::uint8_t> payload;
  for (const auto& value : values) {
    payload.push_back(0);  // string
    payload.insert(payload.end(), value.begin(), value.end());
    payload.push_back(0);
  }
  return actionWithPayload(0x96, payload);
}

inline std::vector<std::uint8_t> actionPushInts(const std::vector<std::int32_t>& values) {
  std::vector<std::uint8_t> payload;
  for (const auto value : values) {
    payload.push_back(7);  // integer
    const auto bits = static_cast<std::uint32_t>(value);
    payload.push_back(static_cast<std::uint8_t>(bits & 0xFFu));
    payload.push_back(static_cast<std::uint8_t>((bits >> 8) & 0xFFu));
    payload.push_back(static_cast<std::uint8_t>((bits >> 16) & 0xFFu));
    payload.push_back(static_cast<std::uint8_t>((bits >> 24) & 0xFFu));
  }
  return actionWithPayload(0x96, payload);
}

inline std::vector<std::uint8_t> actionPushNull() {
  return actionWithPayload(0x96, {2});
}

inline std::vector<std::uint8_t> actionPushUndefined() {
  return actionWithPayload(0x96, {3});
}

inline std::vector<std::uint8_t> actionPushBool(bool value) {
  return actionWithPayload(0x96, {5, static_cast<std::uint8_t>(value ? 1 : 0)});
}

/// ActionInitArray (0x42): the element count is popped from the stack, so the
/// caller pushes the values first and this appends the count plus the opcode.
inline std::vector<std::uint8_t> actionInitArray(std::uint32_t count) {
  auto out = actionPushInts({static_cast<std::int32_t>(count)});
  const auto op = actionSimple(0x42);
  out.insert(out.end(), op.begin(), op.end());
  return out;
}

/// ActionInitObject (0x43): the property count is popped from the stack.
inline std::vector<std::uint8_t> actionInitObject(std::uint32_t count) {
  auto out = actionPushInts({static_cast<std::int32_t>(count)});
  const auto op = actionSimple(0x43);
  out.insert(out.end(), op.begin(), op.end());
  return out;
}

/// ActionGotoFrame (0x81): 0-based frame index.
inline std::vector<std::uint8_t> actionGotoFrame(std::uint16_t frame) {
  return {0x81, static_cast<std::uint8_t>(frame & 0xFFu),
          static_cast<std::uint8_t>((frame >> 8) & 0xFFu)};
}

/// ActionGotoFrame2 (0x9F) with the frame taken from the stack.
inline std::vector<std::uint8_t> actionGotoFrame2(bool play) {
  return {0x9F, static_cast<std::uint8_t>(play ? 0x02 : 0x00)};
}

/// ActionJump / ActionIf (0x99 / 0x9D) with a signed 16-bit offset.
/// Like every action at or above 0x80 it carries a UI16 payload length.
inline std::vector<std::uint8_t> actionBranch(std::uint8_t opcode, std::int16_t offset) {
  const auto raw = static_cast<std::uint16_t>(offset);
  return {opcode, 2, 0, static_cast<std::uint8_t>(raw & 0xFFu),
          static_cast<std::uint8_t>((raw >> 8) & 0xFFu)};
}

/// ActionConstantPool (0x88): pooled strings referenced by index.
inline std::vector<std::uint8_t> actionConstantPool(const std::vector<std::string>& entries) {
  std::vector<std::uint8_t> payload{static_cast<std::uint8_t>(entries.size() & 0xFFu),
                                    static_cast<std::uint8_t>((entries.size() >> 8) & 0xFFu)};
  for (const auto& entry : entries) {
    payload.insert(payload.end(), entry.begin(), entry.end());
    payload.push_back(0);
  }
  return actionWithPayload(0x88, payload);
}

/// ActionPush carrying only constant-pool references (operand type 8).
inline std::vector<std::uint8_t> actionPushConstants(const std::vector<std::uint8_t>& indices) {
  std::vector<std::uint8_t> payload;
  for (const auto index : indices) {
    payload.push_back(8);
    payload.push_back(index);
  }
  return actionWithPayload(0x96, payload);
}

/// ActionDefineFunction (0x9B). The function body sits after the action, not
/// inside its length field, exactly as Flash emits it.
inline std::vector<std::uint8_t> actionDefineFunction(const std::string& name,
                                                      const std::vector<std::string>& params,
                                                      const std::vector<std::uint8_t>& body) {
  std::vector<std::uint8_t> header{name.begin(), name.end()};
  header.push_back(0);
  header.push_back(static_cast<std::uint8_t>(params.size() & 0xFFu));
  header.push_back(static_cast<std::uint8_t>((params.size() >> 8) & 0xFFu));
  for (const auto& param : params) {
    header.insert(header.end(), param.begin(), param.end());
    header.push_back(0);
  }
  header.push_back(static_cast<std::uint8_t>(body.size() & 0xFFu));
  header.push_back(static_cast<std::uint8_t>((body.size() >> 8) & 0xFFu));
  auto out = actionWithPayload(0x9B, header);
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

/// ActionDefineFunction2 (0x8E): parameters are bound to registers.
inline std::vector<std::uint8_t> actionDefineFunction2(
    const std::string& name, const std::vector<std::pair<std::uint8_t, std::string>>& params,
    std::uint8_t register_count, std::uint16_t flags, const std::vector<std::uint8_t>& body) {
  std::vector<std::uint8_t> header{name.begin(), name.end()};
  header.push_back(0);
  header.push_back(static_cast<std::uint8_t>(params.size() & 0xFFu));
  header.push_back(static_cast<std::uint8_t>((params.size() >> 8) & 0xFFu));
  header.push_back(register_count);
  header.push_back(static_cast<std::uint8_t>(flags & 0xFFu));
  header.push_back(static_cast<std::uint8_t>((flags >> 8) & 0xFFu));
  for (const auto& [reg, param] : params) {
    header.push_back(reg);
    header.insert(header.end(), param.begin(), param.end());
    header.push_back(0);
  }
  header.push_back(static_cast<std::uint8_t>(body.size() & 0xFFu));
  header.push_back(static_cast<std::uint8_t>((body.size() >> 8) & 0xFFu));
  auto out = actionWithPayload(0x8E, header);
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

/// ActionSetTarget (0x8B) with a clip path.
inline std::vector<std::uint8_t> actionSetTarget(const std::string& path) {
  std::vector<std::uint8_t> payload{path.begin(), path.end()};
  payload.push_back(0);
  return actionWithPayload(0x8B, payload);
}

/// DoAction (tag 12) carrying `actions`.
inline std::vector<std::uint8_t> tagDoAction(const std::vector<std::uint8_t>& actions) {
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::DoAction, actions);
  return tags;
}

/// DefineButton2 (34) with records and BUTTONCONDACTION entries.
struct ButtonSpec {
  std::uint16_t button_id{0};
  bool track_as_menu{false};
  /// (states, character id, depth)
  std::vector<std::tuple<std::uint8_t, std::uint16_t, std::uint16_t>> records;
  /// (conditions, actions)
  std::vector<std::pair<std::uint16_t, std::vector<std::uint8_t>>> conditions;
  /// Write the last condition with CondActionSize 0 and no list terminator,
  /// the way some producers emit a single click handler.
  bool zero_cond_size{false};
};

inline std::vector<std::uint8_t> tagDefineButton2(const ButtonSpec& spec) {
  BitWriter writer;
  writer.u16(spec.button_id);
  writer.u8(spec.track_as_menu ? 0x01 : 0x00);
  // ActionOffset patched after the records are written.
  const auto action_offset_position = writer.data().size();
  writer.u16(0);
  for (const auto& [states, character_id, depth] : spec.records) {
    writer.u8(states);
    writer.u16(character_id);
    writer.u16(depth);
    writer.matrix(swf::Matrix{});
    writer.align();
    writer.cxform(swf::Cxform{}, true);
    writer.align();
  }
  writer.u8(0);  // end of records
  std::vector<std::uint8_t> payload = writer.data();
  // Measured from the start of the ActionOffset field.
  const auto action_offset = static_cast<std::uint16_t>(payload.size() - 3);
  payload[action_offset_position] = static_cast<std::uint8_t>(action_offset & 0xFFu);
  payload[action_offset_position + 1] = static_cast<std::uint8_t>(action_offset >> 8);
  for (std::size_t i = 0; i < spec.conditions.size(); ++i) {
    const auto& [conditions, actions] = spec.conditions[i];
    const bool last = i + 1 == spec.conditions.size();
    // CondActionSize counts the size field and the condition word.
    const auto size = static_cast<std::uint16_t>(spec.zero_cond_size && last
                                                     ? 0
                                                     : actions.size() + 4);
    payload.push_back(static_cast<std::uint8_t>(size & 0xFFu));
    payload.push_back(static_cast<std::uint8_t>(size >> 8));
    payload.push_back(static_cast<std::uint8_t>(conditions & 0xFFu));
    payload.push_back(static_cast<std::uint8_t>(conditions >> 8));
    payload.insert(payload.end(), actions.begin(), actions.end());
  }
  if (!spec.zero_cond_size) {
    payload.push_back(0);
    payload.push_back(0);
  }
  std::vector<std::uint8_t> tags;
  appendTag(tags, swf::TagCode::DefineButton2, payload);
  return tags;
}

/// A CLIPACTIONRECORD block (ClipActionEndFlag included) for PlaceObject2.
/// SWF 6+ widened the flags to UI32 behind a reserved UI16; SWF 5 stores them
/// as UI16 with no reserved word.
struct ClipActionSpec {
  std::uint32_t events{0};
  std::vector<std::uint8_t> actions;
  /// Emitted as the first byte of the action data for keyPress records.
  std::uint8_t key_code{0};
};

inline std::vector<std::uint8_t> clipActionBlock(const std::vector<ClipActionSpec>& records,
                                                 std::uint8_t version = 10) {
  const bool wide = version >= 6;
  const std::size_t flag_bytes = wide ? 4 : 2;
  std::vector<std::uint8_t> out;
  std::uint32_t all_events = 0;
  for (const auto& record : records) {
    all_events |= record.events;
  }
  const auto push_flags = [&](std::uint32_t flags) {
    for (std::size_t i = 0; i < flag_bytes; ++i) {
      out.push_back(static_cast<std::uint8_t>((flags >> (8 * i)) & 0xFFu));
    }
  };
  if (wide) {
    out.push_back(0);
    out.push_back(0);
  }
  push_flags(all_events);
  for (const auto& record : records) {
    push_flags(record.events);
    // The key code lives inside the action data, and the record length counts
    // it; SWF 5 instead used a separate UI8 before the data.
    std::vector<std::uint8_t> data = record.actions;
    if (wide && (record.events & swf::ClipEventKeyPress) != 0) {
      data.insert(data.begin(), record.key_code);
    }
    const auto size = static_cast<std::uint32_t>(data.size());
    out.push_back(static_cast<std::uint8_t>(size & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((size >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((size >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((size >> 24) & 0xFFu));
    out.insert(out.end(), data.begin(), data.end());
  }
  push_flags(0);
  return out;
}

inline void appendTags(std::vector<std::uint8_t>& out,
                       const std::vector<std::uint8_t>& tags) {
  out.insert(out.end(), tags.begin(), tags.end());
}

}  // namespace reflash::test
