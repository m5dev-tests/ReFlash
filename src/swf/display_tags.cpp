#include "swf/display_tags.h"

#include "swf/action_block.h"
#include "swf/action_tags.h"

#include <algorithm>
#include <cstring>
#include <string>

#include "swf/stream.h"

namespace swf {
namespace {

constexpr float kFixed16Scale = 1.0f / 65536.0f;
constexpr float kFixed8Scale = 1.0f / 256.0f;

void fail(Diagnostic* diagnostic, std::string message, std::size_t offset) {
  if (diagnostic != nullptr) {
    diagnostic->message = std::move(message);
    diagnostic->offset = offset;
  }
}

/// Reads the bit-packed MATRIX record (SWF v19, "The MATRIX record").
std::optional<Matrix> readMatrix(BitReader& bits) {
  Matrix out;
  const auto has_scale = bits.readUnsignedBits(1);
  if (!has_scale) {
    return std::nullopt;
  }
  if (*has_scale != 0) {
    const auto nbits = bits.readUnsignedBits(5);
    if (!nbits) {
      return std::nullopt;
    }
    const auto scale_x = bits.readSignedBits(*nbits);
    const auto scale_y = bits.readSignedBits(*nbits);
    if (!scale_x || !scale_y) {
      return std::nullopt;
    }
    out.scale_x = static_cast<float>(*scale_x) * kFixed16Scale;
    out.scale_y = static_cast<float>(*scale_y) * kFixed16Scale;
  }
  const auto has_rotate = bits.readUnsignedBits(1);
  if (!has_rotate) {
    return std::nullopt;
  }
  if (*has_rotate != 0) {
    const auto nbits = bits.readUnsignedBits(5);
    if (!nbits) {
      return std::nullopt;
    }
    const auto skew0 = bits.readSignedBits(*nbits);
    const auto skew1 = bits.readSignedBits(*nbits);
    if (!skew0 || !skew1) {
      return std::nullopt;
    }
    out.rotate_skew0 = static_cast<float>(*skew0) * kFixed16Scale;
    out.rotate_skew1 = static_cast<float>(*skew1) * kFixed16Scale;
  }
  const auto ntranslate = bits.readUnsignedBits(5);
  if (!ntranslate) {
    return std::nullopt;
  }
  const auto tx = bits.readSignedBits(*ntranslate);
  const auto ty = bits.readSignedBits(*ntranslate);
  if (!tx || !ty) {
    return std::nullopt;
  }
  out.translate_x = *tx;
  out.translate_y = *ty;
  // MATRIX records are byte aligned; the fields after them are byte fields.
  bits.alignToByte();
  return out;
}

/// Reads CXFORM (RGB) or CXFORMWITHALPHA (RGBA).
std::optional<Cxform> readCxform(BitReader& bits, bool with_alpha) {
  Cxform out;
  out.has_alpha = with_alpha;
  const auto has_add = bits.readUnsignedBits(1);
  const auto has_mult = bits.readUnsignedBits(1);
  const auto nbits = bits.readUnsignedBits(4);
  if (!has_add || !has_mult || !nbits) {
    return std::nullopt;
  }
  out.has_add = *has_add != 0;
  out.has_multiply = *has_mult != 0;
  const auto channels = with_alpha ? 4u : 3u;

  if (out.has_multiply) {
    float* terms[4] = {&out.mul_r, &out.mul_g, &out.mul_b, &out.mul_a};
    for (unsigned i = 0; i < channels; ++i) {
      const auto raw = bits.readSignedBits(*nbits);
      if (!raw) {
        return std::nullopt;
      }
      *terms[i] = static_cast<float>(*raw) * kFixed8Scale;
    }
  }
  if (out.has_add) {
    float* terms[4] = {&out.add_r, &out.add_g, &out.add_b, &out.add_a};
    for (unsigned i = 0; i < channels; ++i) {
      const auto raw = bits.readSignedBits(*nbits);
      if (!raw) {
        return std::nullopt;
      }
      *terms[i] = static_cast<float>(*raw);
    }
  }
  // CXFORM records are byte aligned like every other bit-packed record.
  bits.alignToByte();
  return out;
}

std::optional<PlaceObjectTag> parsePlaceObjectV1(std::span<const std::uint8_t> payload,
                                                 Diagnostic* diagnostic) {
  ByteReader reader{payload};
  PlaceObjectTag out;
  const auto character = reader.u16();
  const auto depth = reader.u16();
  if (!character || !depth) {
    fail(diagnostic, "PlaceObject: truncated character/depth", reader.position());
    return std::nullopt;
  }
  out.character_id = *character;
  out.depth = *depth;
  out.has_character = true;

  BitReader bits{reader.rest()};
  auto matrix = readMatrix(bits);
  if (!matrix) {
    fail(diagnostic, "PlaceObject: truncated matrix", reader.position());
    return std::nullopt;
  }
  out.matrix = *matrix;
  out.has_matrix = true;
  // The colour transform is nominally required but some encoders omit it.
  if (bits.remainingBits() >= 6) {
    if (auto cxform = readCxform(bits, false)) {
      out.color_transform = *cxform;
      out.has_color_transform = true;
    }
  }
  return out;
}

std::optional<PlaceObjectTag> parsePlaceObjectV2Or3(TagCode code,
                                                    std::span<const std::uint8_t> payload,
                                                    std::uint8_t swf_version,
                                                    Diagnostic* diagnostic) {
  ByteReader reader{payload};
  const bool v3 = code == TagCode::PlaceObject3;
  const auto flags1 = reader.u8();
  if (!flags1) {
    fail(diagnostic, "PlaceObject: missing flag byte", 0);
    return std::nullopt;
  }
  PlaceObjectTag out;
  out.has_clip_actions = (*flags1 & 0x80u) != 0;
  out.has_clip_depth = (*flags1 & 0x40u) != 0;
  out.has_name = (*flags1 & 0x20u) != 0;
  out.has_ratio = (*flags1 & 0x10u) != 0;
  out.has_color_transform = (*flags1 & 0x08u) != 0;
  out.has_matrix = (*flags1 & 0x04u) != 0;
  out.has_character = (*flags1 & 0x02u) != 0;
  out.has_move = (*flags1 & 0x01u) != 0;

  if (v3) {
    const auto flags2 = reader.u8();
    if (!flags2) {
      fail(diagnostic, "PlaceObject3: missing second flag byte", 1);
      return std::nullopt;
    }
    // Reserved (0x80) and OpaqueBackground (0x40) are not modelled.
    out.has_background_color = (*flags2 & 0x40u) != 0;
    out.has_visible = (*flags2 & 0x20u) != 0;
    out.has_image = (*flags2 & 0x10u) != 0;
    out.has_class_name = (*flags2 & 0x08u) != 0;
    out.has_cache_as_bitmap = (*flags2 & 0x04u) != 0;
    out.has_blend_mode = (*flags2 & 0x02u) != 0;
    out.has_filter_list = (*flags2 & 0x01u) != 0;
  }

  const auto depth = reader.u16();
  if (!depth) {
    fail(diagnostic, "PlaceObject: truncated depth", reader.position());
    return std::nullopt;
  }
  out.depth = *depth;

  if (v3 && (out.has_class_name || (out.has_image && out.has_character))) {
    const auto name = reader.cstring();
    if (!name) {
      fail(diagnostic, "PlaceObject3: truncated class name", reader.position());
      return std::nullopt;
    }
    out.class_name = std::string{*name};
  }
  if (out.has_character) {
    const auto character = reader.u16();
    if (!character) {
      fail(diagnostic, "PlaceObject: truncated character id", reader.position());
      return std::nullopt;
    }
    out.character_id = *character;
  }
  if (out.has_matrix) {
    BitReader bits{reader.rest()};
    auto matrix = readMatrix(bits);
    if (!matrix) {
      fail(diagnostic, "PlaceObject: truncated matrix", reader.position());
      return std::nullopt;
    }
    out.matrix = *matrix;
    // Records are byte aligned, so the padding bits belong to this field.
    bits.alignToByte();
    if (!reader.skip(bits.bytePosition())) {
      fail(diagnostic, "PlaceObject: matrix overruns the tag", reader.position());
      return std::nullopt;
    }
  }
  if (out.has_color_transform) {
    BitReader bits{reader.rest()};
    auto cxform = readCxform(bits, true);
    if (!cxform) {
      fail(diagnostic, "PlaceObject: truncated colour transform", reader.position());
      return std::nullopt;
    }
    out.color_transform = *cxform;
    bits.alignToByte();
    if (!reader.skip(bits.bytePosition())) {
      fail(diagnostic, "PlaceObject: colour transform overruns the tag", reader.position());
      return std::nullopt;
    }
  }
  if (out.has_ratio) {
    const auto ratio = reader.u16();
    if (!ratio) {
      fail(diagnostic, "PlaceObject: truncated ratio", reader.position());
      return std::nullopt;
    }
    out.ratio = *ratio;
  }
  if (out.has_name) {
    const auto name = reader.cstring();
    if (!name) {
      fail(diagnostic, "PlaceObject: truncated name", reader.position());
      return std::nullopt;
    }
    out.name = std::string{*name};
  }
  if (out.has_clip_depth) {
    const auto clip = reader.u16();
    if (!clip) {
      fail(diagnostic, "PlaceObject: truncated clip depth", reader.position());
      return std::nullopt;
    }
    out.clip_depth = *clip;
  }
  if (out.has_filter_list) {
    std::size_t consumed = 0;
    auto filters = parseFilterList(reader.rest(), consumed, diagnostic);
    if (!filters) {
      return std::nullopt;
    }
    out.filters = std::move(*filters);
    if (!reader.skip(consumed)) {
      fail(diagnostic, "PlaceObject3: filter list overruns the tag", reader.position());
      return std::nullopt;
    }
  }
  if (out.has_blend_mode) {
    const auto blend = reader.u8();
    if (!blend) {
      fail(diagnostic, "PlaceObject3: truncated blend mode", reader.position());
      return std::nullopt;
    }
    out.blend_mode = *blend;
  }
  if (out.has_cache_as_bitmap) {
    const auto cache = reader.u8();
    if (!cache) {
      fail(diagnostic, "PlaceObject3: truncated cache-as-bitmap flag", reader.position());
      return std::nullopt;
    }
    out.cache_as_bitmap = *cache != 0;
  }
  if (out.has_visible) {
    const auto visible = reader.u8();
    if (!visible) {
      fail(diagnostic, "PlaceObject3: truncated visible flag", reader.position());
      return std::nullopt;
    }
    out.visible = *visible != 0;
  }
  if (out.has_background_color) {
    const auto r = reader.u8();
    const auto g = reader.u8();
    const auto b = reader.u8();
    const auto a = reader.u8();
    if (!r || !g || !b || !a) {
      fail(diagnostic, "PlaceObject3: truncated background colour", reader.position());
      return std::nullopt;
    }
    out.background_color = Rgba{*r, *g, *b, *a};
  }
  if (out.has_clip_actions) {
    std::size_t consumed = 0;
    auto actions = parseClipActions(reader.rest(), swf_version, consumed, diagnostic);
    if (!actions) {
      return std::nullopt;
    }
    out.clip_actions = std::move(*actions);
    if (!reader.skip(consumed)) {
      fail(diagnostic, "PlaceObject: clip actions overrun the tag", reader.position());
      return std::nullopt;
    }
  }
  return out;
}

/// Reads one FLOAT (IEEE-754 single) from `reader`.
std::optional<float> readFloat(ByteReader& reader) {
  const auto bits = reader.u32();
  if (!bits) {
    return std::nullopt;
  }
  const std::uint32_t raw = *bits;
  float value = 0.0f;
  static_assert(sizeof(value) == sizeof(raw), "float must be 32 bits");
  std::memcpy(&value, &raw, sizeof(value));
  return value;
}

/// Reads one FILTER record (the filter id byte and its payload).
std::optional<Filter> readFilter(ByteReader& reader, Diagnostic* diagnostic) {
  const auto id = reader.u8();
  if (!id) {
    fail(diagnostic, "FILTERLIST: truncated filter id", reader.position());
    return std::nullopt;
  }
  Filter filter;
  filter.kind = static_cast<FilterKind>(*id);

  const auto readColor = [&reader]() -> std::optional<Rgba> {
    const auto r = reader.u8();
    const auto g = reader.u8();
    const auto b = reader.u8();
    const auto a = reader.u8();
    if (!r || !g || !b || !a) {
      return std::nullopt;
    }
    return Rgba{*r, *g, *b, *a};
  };
  // The low five bits of every filter flag byte hold the pass count.
  const auto applyPasses = [&filter](std::uint8_t flags) {
    const std::uint8_t passes = static_cast<std::uint8_t>(flags & 0x1Fu);
    filter.passes = passes == 0 ? std::uint8_t{1} : passes;
  };

  switch (filter.kind) {
    case FilterKind::DropShadow:
    case FilterKind::Glow: {
      const auto color = readColor();
      const auto blur_x = reader.fixed16();
      const auto blur_y = reader.fixed16();
      if (!color || !blur_x || !blur_y) {
        fail(diagnostic, "FILTERLIST: truncated shadow/glow filter", reader.position());
        return std::nullopt;
      }
      filter.color = *color;
      filter.blur_x = *blur_x;
      filter.blur_y = *blur_y;
      if (filter.kind == FilterKind::DropShadow) {
        const auto angle = reader.fixed16();
        const auto distance = reader.fixed16();
        if (!angle || !distance) {
          fail(diagnostic, "FILTERLIST: truncated drop shadow offset", reader.position());
          return std::nullopt;
        }
        filter.angle = *angle;
        filter.distance = *distance;
      }
      const auto strength = reader.fixed8();
      const auto flags = reader.u8();
      if (!strength || !flags) {
        fail(diagnostic, "FILTERLIST: truncated shadow/glow tail", reader.position());
        return std::nullopt;
      }
      filter.strength = *strength;
      filter.inner = (*flags & 0x80u) != 0;
      filter.knockout = (*flags & 0x40u) != 0;
      filter.composite_source = (*flags & 0x20u) != 0;
      applyPasses(*flags);
      return filter;
    }
    case FilterKind::Blur: {
      const auto blur_x = reader.fixed16();
      const auto blur_y = reader.fixed16();
      const auto flags = reader.u8();
      if (!blur_x || !blur_y || !flags) {
        fail(diagnostic, "FILTERLIST: truncated blur filter", reader.position());
        return std::nullopt;
      }
      filter.blur_x = *blur_x;
      filter.blur_y = *blur_y;
      applyPasses(*flags);
      return filter;
    }
    case FilterKind::Bevel: {
      const auto shadow = readColor();
      const auto highlight = readColor();
      const auto blur_x = reader.fixed16();
      const auto blur_y = reader.fixed16();
      const auto angle = reader.fixed16();
      const auto distance = reader.fixed16();
      const auto strength = reader.fixed8();
      const auto flags = reader.u8();
      if (!shadow || !highlight || !blur_x || !blur_y || !angle || !distance || !strength ||
          !flags) {
        fail(diagnostic, "FILTERLIST: truncated bevel filter", reader.position());
        return std::nullopt;
      }
      filter.color = *shadow;
      filter.highlight_color = *highlight;
      filter.blur_x = *blur_x;
      filter.blur_y = *blur_y;
      filter.angle = *angle;
      filter.distance = *distance;
      filter.strength = *strength;
      filter.inner = (*flags & 0x80u) != 0;
      filter.knockout = (*flags & 0x40u) != 0;
      filter.composite_source = (*flags & 0x20u) != 0;
      filter.on_top = (*flags & 0x10u) != 0;
      applyPasses(*flags);
      return filter;
    }
    case FilterKind::GradientGlow:
    case FilterKind::GradientBevel: {
      const auto count = reader.u8();
      if (!count) {
        fail(diagnostic, "FILTERLIST: truncated gradient filter", reader.position());
        return std::nullopt;
      }
      for (std::uint8_t i = 0; i < *count; ++i) {
        const auto color = readColor();
        const auto ratio = reader.u8();
        if (!color || !ratio) {
          fail(diagnostic, "FILTERLIST: truncated gradient record", reader.position());
          return std::nullopt;
        }
        filter.gradient.push_back(FilterGradientRecord{*color, *ratio});
      }
      const auto blur_x = reader.fixed16();
      const auto blur_y = reader.fixed16();
      const auto angle = reader.fixed16();
      const auto distance = reader.fixed16();
      const auto strength = reader.fixed8();
      const auto flags = reader.u8();
      if (!blur_x || !blur_y || !angle || !distance || !strength || !flags) {
        fail(diagnostic, "FILTERLIST: truncated gradient filter tail", reader.position());
        return std::nullopt;
      }
      filter.blur_x = *blur_x;
      filter.blur_y = *blur_y;
      filter.angle = *angle;
      filter.distance = *distance;
      filter.strength = *strength;
      filter.inner = (*flags & 0x80u) != 0;
      filter.knockout = (*flags & 0x40u) != 0;
      filter.composite_source = (*flags & 0x20u) != 0;
      if (filter.kind == FilterKind::GradientBevel) {
        filter.on_top = (*flags & 0x10u) != 0;
      }
      applyPasses(*flags);
      return filter;
    }
    case FilterKind::Convolution: {
      const auto matrix_x = reader.u8();
      const auto matrix_y = reader.u8();
      const auto divisor = readFloat(reader);
      const auto bias = readFloat(reader);
      const auto flags = reader.u8();
      if (!matrix_x || !matrix_y || !divisor || !bias || !flags) {
        fail(diagnostic, "FILTERLIST: truncated convolution header", reader.position());
        return std::nullopt;
      }
      filter.matrix_x = *matrix_x;
      filter.matrix_y = *matrix_y;
      filter.divisor = *divisor;
      filter.bias = *bias;
      // Flag bits 0 and 1: PreserveAlpha then Clamp (reserved bits above).
      filter.preserve_alpha = (*flags & 0x01u) != 0;
      filter.clamp_mode = (*flags & 0x02u) != 0;
      const auto entries = static_cast<std::size_t>(*matrix_x) * *matrix_y;
      filter.kernel.reserve(std::min<std::size_t>(entries, 256));
      for (std::size_t i = 0; i < entries; ++i) {
        const auto value = readFloat(reader);
        if (!value) {
          fail(diagnostic, "FILTERLIST: truncated convolution kernel", reader.position());
          return std::nullopt;
        }
        filter.kernel.push_back(*value);
      }
      return filter;
    }
    case FilterKind::ColorMatrix: {
      for (std::size_t i = 0; i < filter.color_matrix.size(); ++i) {
        const auto value = readFloat(reader);
        if (!value) {
          fail(diagnostic, "FILTERLIST: truncated colour matrix", reader.position());
          return std::nullopt;
        }
        filter.color_matrix[i] = *value;
      }
      return filter;
    }
  }
  fail(diagnostic, "FILTERLIST: unknown filter id", reader.position());
  return std::nullopt;
}

std::optional<std::vector<Filter>> parseFilterListImpl(std::span<const std::uint8_t> payload,
                                                       std::size_t& consumed,
                                                       Diagnostic* diagnostic) {
  ByteReader reader{payload};
  const auto count = reader.u8();
  if (!count) {
    fail(diagnostic, "FILTERLIST: missing count", 0);
    return std::nullopt;
  }
  std::vector<Filter> filters;
  filters.reserve(std::min<std::size_t>(*count, 8));
  for (std::uint8_t i = 0; i < *count; ++i) {
    auto filter = readFilter(reader, diagnostic);
    if (!filter) {
      return std::nullopt;
    }
    filters.push_back(std::move(*filter));
  }
  consumed = reader.position();
  return filters;
}

/// Groups a sprite's control tags into frames.
std::optional<std::vector<TimelineFrame>> groupFrames(
    std::span<const std::uint8_t> tag_stream, std::uint8_t swf_version,
    std::vector<std::pair<std::string, std::uint16_t>>* labels, Diagnostic* diagnostic,
    std::vector<ActionCode>* init_actions = nullptr) {
  std::vector<TimelineFrame> frames;
  TimelineFrame current;
  TagWalker walker{tag_stream};
  while (const auto tag = walker.next()) {
    const auto payload = walker.payload(*tag);
    switch (tag->code) {
      case TagCode::End:
        break;
      case TagCode::ShowFrame:
        frames.push_back(std::move(current));
        current = TimelineFrame{};
        continue;
      case TagCode::PlaceObject:
      case TagCode::PlaceObject2:
      case TagCode::PlaceObject3: {
        // Each tag carries its own length, so one unreadable control record is
        // skipped in place instead of discarding the whole sprite.
        auto place = parsePlaceObject(tag->code, payload, swf_version, diagnostic);
        if (!place) {
          break;
        }
        ControlOp op;
        op.kind = ControlOpKind::Place;
        op.place = std::move(*place);
        current.ops.push_back(std::move(op));
        break;
      }
      case TagCode::RemoveObject:
      case TagCode::RemoveObject2: {
        auto remove = parseRemoveObject(tag->code, payload, diagnostic);
        if (!remove) {
          break;
        }
        ControlOp op;
        op.kind = ControlOpKind::Remove;
        op.remove = *remove;
        current.ops.push_back(std::move(op));
        break;
      }
      case TagCode::DoAction: {
        current.actions.push_back(decodeActionBlock(payload));
        break;
      }
      case TagCode::DoInitAction: {
        // The payload is a UI16 character id followed by the action block.
        if (init_actions != nullptr && payload.size() > 2) {
          init_actions->push_back(decodeActionBlock(payload.subspan(2)));
        }
        break;
      }
      case TagCode::FrameLabel: {
        auto label = parseFrameLabel(payload, diagnostic);
        if (!label) {
          break;
        }
        if (labels != nullptr) {
          labels->emplace_back(label->name,
                               static_cast<std::uint16_t>(frames.size() + 1));
        }
        break;
      }
      default:
        break;
    }
    if (tag->code == TagCode::End) {
      break;
    }
  }
  if (walker.failed()) {
    if (diagnostic != nullptr) {
      *diagnostic = walker.diagnostic();
    }
    return std::nullopt;
  }
  if (!current.empty()) {
    frames.push_back(std::move(current));
  }
  return frames;
}

}  // namespace

std::optional<std::vector<Filter>> parseFilterList(std::span<const std::uint8_t> payload,
                                                   std::size_t& consumed,
                                                   Diagnostic* diagnostic) {
  return parseFilterListImpl(payload, consumed, diagnostic);
}

bool isControlTag(TagCode code) noexcept {
  switch (code) {
    case TagCode::ShowFrame:
    case TagCode::PlaceObject:
    case TagCode::PlaceObject2:
    case TagCode::PlaceObject3:
    case TagCode::RemoveObject:
    case TagCode::RemoveObject2:
    case TagCode::StartSound:
    case TagCode::FrameLabel:
      return true;
    default:
      return false;
  }
}

std::optional<Rgba> parseSetBackgroundColor(std::span<const std::uint8_t> payload,
                                            Diagnostic* diagnostic) {
  if (payload.size() < 3) {
    fail(diagnostic, "SetBackgroundColor: truncated colour", payload.size());
    return std::nullopt;
  }
  return Rgba{payload[0], payload[1], payload[2], 255};
}

std::optional<PlaceObjectTag> parsePlaceObject(TagCode code,
                                               std::span<const std::uint8_t> payload,
                                               std::uint8_t swf_version,
                                               Diagnostic* diagnostic) {
  switch (code) {
    case TagCode::PlaceObject:
      return parsePlaceObjectV1(payload, diagnostic);
    case TagCode::PlaceObject2:
    case TagCode::PlaceObject3:
      return parsePlaceObjectV2Or3(code, payload, swf_version, diagnostic);
    default:
      return std::nullopt;
  }
}

std::optional<RemoveObjectTag> parseRemoveObject(TagCode code,
                                                 std::span<const std::uint8_t> payload,
                                                 Diagnostic* diagnostic) {
  ByteReader reader{payload};
  RemoveObjectTag out;
  if (code == TagCode::RemoveObject) {
    const auto character = reader.u16();
    if (!character) {
      fail(diagnostic, "RemoveObject: truncated character id", 0);
      return std::nullopt;
    }
    out.character_id = *character;
  } else if (code != TagCode::RemoveObject2) {
    return std::nullopt;
  }
  const auto depth = reader.u16();
  if (!depth) {
    fail(diagnostic, "RemoveObject: truncated depth", reader.position());
    return std::nullopt;
  }
  out.depth = *depth;
  return out;
}

std::optional<SpriteDefinition> parseDefineSprite(std::span<const std::uint8_t> payload,
                                                  std::uint8_t swf_version,
                                                  Diagnostic* diagnostic) {
  ByteReader reader{payload};
  SpriteDefinition out;
  const auto id = reader.u16();
  const auto frames = reader.u16();
  if (!id || !frames) {
    fail(diagnostic, "DefineSprite: truncated header", reader.position());
    return std::nullopt;
  }
  out.sprite_id = *id;
  out.frame_count = *frames;

  auto parsed =
      groupFrames(reader.rest(), swf_version, &out.frame_labels, diagnostic, &out.init_actions);
  if (!parsed) {
    return std::nullopt;
  }
  out.frames = std::move(*parsed);
  return out;
}

std::optional<FrameLabelTag> parseFrameLabel(std::span<const std::uint8_t> payload,
                                             Diagnostic* diagnostic) {
  ByteReader reader{payload};
  const auto name = reader.cstring();
  if (!name) {
    fail(diagnostic, "FrameLabel: missing name", 0);
    return std::nullopt;
  }
  FrameLabelTag out;
  out.name = std::string{*name};
  // SWF 6+ appends a NamedAnchor flag byte.
  if (const auto anchor = reader.u8()) {
    out.named_anchor = *anchor != 0;
  }
  return out;
}

std::optional<std::vector<ExportAsset>> parseExportAssets(std::span<const std::uint8_t> payload,
                                                          Diagnostic* diagnostic) {
  ByteReader reader{payload};
  const auto count = reader.u16();
  if (!count) {
    fail(diagnostic, "ExportAssets: missing count", 0);
    return std::nullopt;
  }
  std::vector<ExportAsset> out;
  out.reserve(*count);
  for (std::uint16_t i = 0; i < *count; ++i) {
    const auto id = reader.u16();
    const auto name = reader.cstring();
    if (!id || !name) {
      fail(diagnostic, "ExportAssets: truncated entry", reader.position());
      return std::nullopt;
    }
    out.push_back(ExportAsset{*id, std::string{*name}});
  }
  return out;
}

std::optional<std::vector<SymbolClassEntry>> parseSymbolClass(
    std::span<const std::uint8_t> payload, Diagnostic* diagnostic) {
  ByteReader reader{payload};
  const auto count = reader.u16();
  if (!count) {
    fail(diagnostic, "SymbolClass: missing count", 0);
    return std::nullopt;
  }
  std::vector<SymbolClassEntry> out;
  out.reserve(*count);
  for (std::uint16_t i = 0; i < *count; ++i) {
    const auto id = reader.u16();
    const auto name = reader.cstring();
    if (!id || !name) {
      fail(diagnostic, "SymbolClass: truncated entry", reader.position());
      return std::nullopt;
    }
    out.push_back(SymbolClassEntry{*id, std::string{*name}});
  }
  return out;
}

}  // namespace swf
