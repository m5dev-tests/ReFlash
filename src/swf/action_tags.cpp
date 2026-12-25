#include "swf/action_block.h"
#include "swf/action_tags.h"

#include <string>

#include "swf/stream.h"

namespace swf {
namespace {

void fail(Diagnostic* diagnostic, std::string message, std::size_t offset) {
  if (diagnostic != nullptr) {
    diagnostic->message = std::move(message);
    diagnostic->offset = offset;
  }
}

/// Reads one BUTTONRECORD, or nullopt at the terminating zero flag byte.
std::optional<std::optional<ButtonRecord>> readButtonRecord(ByteReader& reader,
                                                            Diagnostic* diagnostic) {
  const auto flags = reader.u8();
  if (!flags) {
    fail(diagnostic, "BUTTONRECORD: truncated flags", reader.position());
    return std::nullopt;
  }
  if (*flags == 0) {
    return std::optional<ButtonRecord>{};  // terminator
  }
  ButtonRecord record;
  record.states = static_cast<std::uint8_t>(*flags & 0x0Fu);
  record.has_blend_mode = (*flags & 0x20u) != 0;
  const auto character = reader.u16();
  const auto depth = reader.u16();
  if (!character || !depth) {
    fail(diagnostic, "BUTTONRECORD: truncated character/depth", reader.position());
    return std::nullopt;
  }
  record.character_id = *character;
  record.depth = *depth;

  BitReader bits{reader.rest()};
  // MATRIX is inline here (no length prefix).
  Matrix matrix;
  const auto has_scale = bits.readUnsignedBits(1);
  if (!has_scale) {
    fail(diagnostic, "BUTTONRECORD: truncated matrix", reader.position());
    return std::nullopt;
  }
  if (*has_scale != 0) {
    const auto nbits = bits.readUnsignedBits(5);
    if (!nbits) {
      return std::nullopt;
    }
    const auto sx = bits.readSignedBits(*nbits);
    const auto sy = bits.readSignedBits(*nbits);
    if (!sx || !sy) {
      return std::nullopt;
    }
    matrix.scale_x = static_cast<float>(*sx) / 65536.0f;
    matrix.scale_y = static_cast<float>(*sy) / 65536.0f;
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
    matrix.rotate_skew0 = static_cast<float>(*skew0) / 65536.0f;
    matrix.rotate_skew1 = static_cast<float>(*skew1) / 65536.0f;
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
  matrix.translate_x = *tx;
  matrix.translate_y = *ty;
  bits.alignToByte();
  if (!reader.skip(bits.bytePosition())) {
    fail(diagnostic, "BUTTONRECORD: matrix overruns the record", reader.position());
    return std::nullopt;
  }

  // CXFORMWITHALPHA follows, also inline.
  BitReader cxform_bits{reader.rest()};
  const auto has_add = cxform_bits.readUnsignedBits(1);
  const auto has_mult = cxform_bits.readUnsignedBits(1);
  const auto cxform_nbits = cxform_bits.readUnsignedBits(4);
  if (!has_add || !has_mult || !cxform_nbits) {
    fail(diagnostic, "BUTTONRECORD: truncated colour transform", reader.position());
    return std::nullopt;
  }
  Cxform cxform;
  cxform.has_alpha = true;
  cxform.has_add = *has_add != 0;
  cxform.has_multiply = *has_mult != 0;
  float* mul_terms[4] = {&cxform.mul_r, &cxform.mul_g, &cxform.mul_b, &cxform.mul_a};
  float* add_terms[4] = {&cxform.add_r, &cxform.add_g, &cxform.add_b, &cxform.add_a};
  if (cxform.has_multiply) {
    for (float* term : mul_terms) {
      const auto raw = cxform_bits.readSignedBits(*cxform_nbits);
      if (!raw) {
        return std::nullopt;
      }
      *term = static_cast<float>(*raw) / 256.0f;
    }
  }
  if (cxform.has_add) {
    for (float* term : add_terms) {
      const auto raw = cxform_bits.readSignedBits(*cxform_nbits);
      if (!raw) {
        return std::nullopt;
      }
      *term = static_cast<float>(*raw);
    }
  }
  cxform_bits.alignToByte();
  if (!reader.skip(cxform_bits.bytePosition())) {
    fail(diagnostic, "BUTTONRECORD: colour transform overruns the record", reader.position());
    return std::nullopt;
  }
  record.matrix = matrix;
  record.cxform = cxform;
  record.has_cxform = cxform.has_add || cxform.has_multiply;

  if (record.has_blend_mode) {
    const auto blend = reader.u8();
    const auto filter_count = reader.u8();
    if (!blend || !filter_count) {
      fail(diagnostic, "BUTTONRECORD: truncated blend/filter data", reader.position());
      return std::nullopt;
    }
    record.blend_mode = *blend;
    if (*filter_count != 0) {
      std::size_t consumed = 0;
      if (!parseFilterList(reader.rest(), consumed, diagnostic)) {
        return std::nullopt;
      }
      if (!reader.skip(consumed)) {
        return std::nullopt;
      }
    }
  }
  return std::optional<ButtonRecord>{record};
}

}  // namespace

std::optional<std::vector<ClipActionRecord>> parseClipActions(
    std::span<const std::uint8_t> payload, std::uint8_t swf_version, std::size_t& consumed,
    Diagnostic* diagnostic) {
  ByteReader reader{payload};
  std::vector<ClipActionRecord> records;
  consumed = 0;
  // SWF 5 stores the flags as UI16; SWF 6 widened AllEventFlags and the record
  // flags to UI32 and put a reserved UI16 in front of them.
  const bool wide_flags = swf_version == 0 || swf_version >= 6;
  if (wide_flags) {
    if (!reader.u16()) {
      fail(diagnostic, "CLIPACTIONS: missing reserved field", 0);
      return std::nullopt;
    }
  }
  const auto read_flags = [&]() -> std::optional<std::uint32_t> {
    if (!wide_flags) {
      const auto narrow = reader.u16();
      if (!narrow) {
        return std::nullopt;
      }
      return static_cast<std::uint32_t>(*narrow);
    }
    return reader.u32();
  };

  const auto all_events = read_flags();
  if (!all_events) {
    fail(diagnostic, "CLIPACTIONS: missing event flags", reader.position());
    return std::nullopt;
  }
  for (;;) {
    if (reader.remaining() < (wide_flags ? 4u : 2u)) {
      // Some files end the list with a truncated flag word instead of a full
      // zero record; treat that as the end rather than as a broken tag.
      break;
    }
    const auto event_flags = read_flags();
    if (!event_flags) {
      fail(diagnostic, "CLIPACTIONS: truncated record flags", reader.position());
      return std::nullopt;
    }
    if (*event_flags == 0) {
      break;
    }
    ClipActionRecord record;
    record.events = *event_flags;
    const auto length = reader.u32();
    if (!length) {
      fail(diagnostic, "CLIPACTIONS: truncated action length", reader.position());
      return std::nullopt;
    }
    auto actions = reader.subspan(*length);
    if (!actions) {
      fail(diagnostic, "CLIPACTIONS: action block overruns the tag", reader.position());
      return std::nullopt;
    }
    // A key-press record stores its key code as the first byte of the action
    // data, and the record length counts that byte.
    if ((record.events & ClipEventKeyPress) != 0) {
      if (actions->empty()) {
        fail(diagnostic, "CLIPACTIONS: key-press record without a key code", reader.position());
        return std::nullopt;
      }
      record.key_code = actions->front();
      actions = actions->subspan(1);
    }
    record.actions = decodeActionBlock(*actions);
    records.push_back(std::move(record));
  }
  consumed = reader.position();
  return records;
}

std::optional<ButtonDefinition> parseDefineButton2(std::span<const std::uint8_t> payload,
                                                   Diagnostic* diagnostic) {
  ByteReader reader{payload};
  ButtonDefinition button;
  const auto id = reader.u16();
  const auto flags = reader.u8();
  const auto action_offset = reader.u16();
  if (!id || !flags || !action_offset) {
    fail(diagnostic, "DefineButton2: truncated header", reader.position());
    return std::nullopt;
  }
  button.button_id = *id;
  button.track_as_menu = (*flags & 0x01u) != 0;

  for (;;) {
    const std::size_t record_start = reader.position();
    auto record = readButtonRecord(reader, diagnostic);
    if (!record) {
      return std::nullopt;
    }
    if (!record->has_value()) {
      break;
    }
    if (reader.position() == record_start) {
      fail(diagnostic, "DefineButton2: button record made no progress", reader.position());
      return std::nullopt;
    }
    button.records.push_back(std::move(**record));
  }

  if (*action_offset > 0) {
    // ActionOffset counts from the start of the ActionOffset field itself, not
    // from the end of it.
    const std::size_t actions_start = 3 + static_cast<std::size_t>(*action_offset);
    if (actions_start > payload.size()) {
      fail(diagnostic, "DefineButton2: action offset past the tag", reader.position());
      return std::nullopt;
    }
    ByteReader action_reader{payload.subspan(actions_start)};
    const auto read_condition = [&action_reader](ButtonCondAction& condition) {
      const auto conditions = action_reader.u16();
      if (!conditions) {
        return false;
      }
      condition.conditions = *conditions;
      // The key code shares the condition word (bits 9..15) in SWF 6 and later.
      if ((*conditions & ButtonKeyPress) != 0) {
        condition.key_code = static_cast<std::uint16_t>((*conditions >> 9) & 0x7Fu);
      }
      return true;
    };
    for (;;) {
      const auto size = action_reader.u16();
      if (!size) {
        fail(diagnostic, "DefineButton2: truncated condition record", reader.position());
        return std::nullopt;
      }
      if (*size == 0) {
        // A zero size normally ends the list, but some producers write it for
        // the final record and let its actions run to the end of the tag.
        if (action_reader.remaining() < 2) {
          break;
        }
        ButtonCondAction condition;
        if (!read_condition(condition)) {
          break;
        }
        condition.actions = decodeActionBlock(action_reader.rest());
        button.conditions.push_back(std::move(condition));
        break;
      }
      ButtonCondAction condition;
      if (!read_condition(condition)) {
        fail(diagnostic, "DefineButton2: truncated condition flags", reader.position());
        return std::nullopt;
      }
      // CondActionSize counts the size field and the condition word.
      const std::size_t action_bytes = *size > 4 ? static_cast<std::size_t>(*size) - 4 : 0;
      const auto actions = action_reader.subspan(action_bytes);
      if (!actions) {
        fail(diagnostic, "DefineButton2: action block overruns the tag", reader.position());
        return std::nullopt;
      }
      condition.actions = decodeActionBlock(*actions);
      button.conditions.push_back(std::move(condition));
    }
  }
  return button;
}

std::optional<ButtonDefinition> parseDefineButton(std::span<const std::uint8_t> payload,
                                                  Diagnostic* diagnostic) {
  ByteReader reader{payload};
  ButtonDefinition button;
  const auto id = reader.u16();
  if (!id) {
    fail(diagnostic, "DefineButton: truncated id", reader.position());
    return std::nullopt;
  }
  button.button_id = *id;

  for (;;) {
    auto record = readButtonRecord(reader, diagnostic);
    if (!record) {
      return std::nullopt;
    }
    if (!record->has_value()) {
      break;
    }
    button.records.push_back(std::move(**record));
  }

  // The rest of the tag is a normal tag stream: character definitions plus the
  // DoAction that runs on release.
  TagWalker walker{reader.rest()};
  while (const auto tag = walker.next()) {
    if (tag->code == TagCode::End) {
      break;
    }
    if (tag->code == TagCode::DoAction) {
      button.legacy_actions = decodeActionBlock(walker.payload(*tag));
    }
  }
  if (walker.failed()) {
    fail(diagnostic, "DefineButton: " + walker.diagnostic().message, reader.position());
    return std::nullopt;
  }
  return button;
}

}  // namespace swf
