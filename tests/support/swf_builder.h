#pragma once

// Shared SWF writer helpers for tests: bit-level records (RECT/MATRIX/CXFORM),
// tag framing and a handful of display-list tag builders.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "swf/display_tags.h"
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
};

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
  if (spec.blend_mode) {
    writer.u8(*spec.blend_mode);
  }
  if (spec.visible) {
    writer.u8(*spec.visible ? 1 : 0);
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

inline void appendTags(std::vector<std::uint8_t>& out,
                       const std::vector<std::uint8_t>& tags) {
  out.insert(out.end(), tags.begin(), tags.end());
}

}  // namespace reflash::test
