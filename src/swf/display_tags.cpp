#include "swf/display_tags.h"

#include <algorithm>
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
    // FILTERLIST is not modelled yet (Milestone 8, bitmap filters); skip it by
    // stopping here rather than mis-parsing the trailing fields.
    fail(diagnostic,
         "PlaceObject3: filter lists are not supported yet", reader.position());
    return std::nullopt;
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
  // has_clip_actions is recorded as a flag only; SWF 5 event handlers are
  // ActionScript 1/2 data that later milestones interpret.
  return out;
}

/// Groups a sprite's control tags into frames.
std::optional<std::vector<TimelineFrame>> groupFrames(std::span<const std::uint8_t> tag_stream,
                                                      std::vector<std::pair<std::string,
                                                                            std::uint16_t>>* labels,
                                                      Diagnostic* diagnostic) {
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
        auto place = parsePlaceObject(tag->code, payload, diagnostic);
        if (!place) {
          return std::nullopt;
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
          return std::nullopt;
        }
        ControlOp op;
        op.kind = ControlOpKind::Remove;
        op.remove = *remove;
        current.ops.push_back(std::move(op));
        break;
      }
      case TagCode::FrameLabel: {
        auto label = parseFrameLabel(payload, diagnostic);
        if (!label) {
          return std::nullopt;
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
                                               Diagnostic* diagnostic) {
  switch (code) {
    case TagCode::PlaceObject:
      return parsePlaceObjectV1(payload, diagnostic);
    case TagCode::PlaceObject2:
    case TagCode::PlaceObject3:
      return parsePlaceObjectV2Or3(code, payload, diagnostic);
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

  auto parsed = groupFrames(reader.rest(), &out.frame_labels, diagnostic);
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
