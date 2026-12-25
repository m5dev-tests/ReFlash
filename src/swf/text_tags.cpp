#include "swf/text_tags.h"

#include <algorithm>
#include <string>
#include <utility>

namespace swf {
namespace {

/// One MSB-first reader for the whole tag: text tags interleave byte-aligned
/// fields with bit-level RECT/MATRIX records. Failures latch and return zeros
/// so the parsers stay linear; callers check once at the end.
class TagParser {
 public:
  TagParser(std::span<const std::uint8_t> data, std::string_view stage)
      : data_(data), bits_(data), stage_(stage), size_(data.size()) {}

  std::uint8_t u8() {
    const auto value = bits_.readAlignedU8();
    if (!value) {
      fail();
      return 0;
    }
    return *value;
  }

  std::uint16_t u16() {
    const auto value = bits_.readAlignedU16();
    if (!value) {
      fail();
      return 0;
    }
    return *value;
  }

  std::uint32_t u32() {
    const auto value = bits_.readAlignedU32();
    if (!value) {
      fail();
      return 0;
    }
    return *value;
  }

  std::int16_t i16() { return static_cast<std::int16_t>(u16()); }

  std::uint32_t ub(unsigned count) {
    const auto value = bits_.readUnsignedBits(count);
    if (!value) {
      fail();
      return 0;
    }
    return *value;
  }

  std::int32_t sb(unsigned count) {
    const auto value = bits_.readSignedBits(count);
    if (!value) {
      fail();
      return 0;
    }
    return *value;
  }

  /// NUL-terminated string; the terminator is consumed.
  std::string cstring() {
    std::string text;
    while (!failed_) {
      const auto byte = bits_.readAlignedU8();
      if (!byte) {
        fail();
        break;
      }
      if (*byte == 0) {
        break;
      }
      text.push_back(static_cast<char>(*byte));
    }
    return text;
  }

  std::string fixedString(std::size_t length) {
    std::string text;
    text.reserve(length);
    for (std::size_t i = 0; i < length && !failed_; ++i) {
      text.push_back(static_cast<char>(u8()));
    }
    return text;
  }

  Rgb rgb() { return Rgb{u8(), u8(), u8()}; }

  Rgba rgba() { return Rgba{u8(), u8(), u8(), u8()}; }

  Rect rect() {
    const auto value = bits_.readRect();
    if (!value) {
      fail();
      return {};
    }
    return *value;
  }

  Matrix matrix() {
    Matrix matrix;
    if (ub(1) != 0) {
      const unsigned nbits = ub(5);
      matrix.scale_x = static_cast<float>(sb(nbits)) / 65536.0f;
      matrix.scale_y = static_cast<float>(sb(nbits)) / 65536.0f;
    }
    if (ub(1) != 0) {
      const unsigned nbits = ub(5);
      matrix.rotate_skew0 = static_cast<float>(sb(nbits)) / 65536.0f;
      matrix.rotate_skew1 = static_cast<float>(sb(nbits)) / 65536.0f;
    }
    const unsigned translate_bits = ub(5);
    matrix.translate_x = sb(translate_bits);
    matrix.translate_y = sb(translate_bits);
    bits_.alignToByte();
    return matrix;
  }

  void align() { bits_.alignToByte(); }

  void seek(std::size_t byte_offset) {
    if (byte_offset > size_) {
      fail();
      return;
    }
    bits_.seekBytes(byte_offset);
  }

  std::size_t position() const { return bits_.bytePosition(); }
  std::size_t size() const { return size_; }
  bool failed() const { return failed_; }
  const Diagnostic& diagnostic() const { return diagnostic_; }

  std::span<const std::uint8_t> window(std::size_t begin, std::size_t length) const {
    if (begin > size_ || length > size_ - begin) {
      return {};
    }
    return data_.subspan(begin, length);
  }

 private:
  void fail() {
    if (failed_) {
      return;
    }
    failed_ = true;
    diagnostic_ = Diagnostic{std::string{"truncated or malformed "} + std::string{stage_},
                             bits_.bytePosition()};
  }

  std::span<const std::uint8_t> data_{};
  BitReader bits_;
  std::string_view stage_;
  std::size_t size_{0};
  bool failed_{false};
  Diagnostic diagnostic_{};
};

/// Reads the glyph outlines described by an offset table whose entries are
/// relative to `table_start`.
std::vector<Shape> readGlyphs(TagParser& parser, std::size_t table_start,
                              const std::vector<std::uint32_t>& offsets) {
  std::vector<Shape> glyphs;
  if (offsets.size() < 2) {
    return glyphs;
  }
  glyphs.reserve(offsets.size() - 1);
  for (std::size_t i = 0; i + 1 < offsets.size(); ++i) {
    const std::size_t begin = table_start + offsets[i];
    const std::size_t end = table_start + offsets[i + 1];
    if (end <= begin || begin > parser.size() || end > parser.size()) {
      // Broken offsets: keep the glyphs that parsed rather than sinking the font.
      break;
    }
    auto glyph = parseGlyphShape(parser.window(begin, end - begin));
    if (!glyph) {
      break;
    }
    glyphs.push_back(std::move(*glyph));
  }
  return glyphs;
}

}  // namespace

std::size_t TextDefinition::glyphCount() const noexcept {
  std::size_t total = 0;
  for (const auto& run : runs) {
    total += run.glyphs.size();
  }
  return total;
}

std::optional<std::uint16_t> Font::glyphForCode(std::uint32_t code) const {
  for (std::size_t i = 0; i < code_table.size(); ++i) {
    if (code_table[i] == code) {
      return static_cast<std::uint16_t>(i);
    }
  }
  return std::nullopt;
}

std::int32_t Font::advanceFor(std::uint16_t glyph_index) const {
  if (glyph_index < layout.advances.size()) {
    return layout.advances[glyph_index];
  }
  return emSquare() / 2;
}

std::int16_t Font::kerningFor(std::uint16_t code1, std::uint16_t code2) const {
  for (const auto& record : layout.kerning) {
    if (record.code1 == code1 && record.code2 == code2) {
      return record.adjustment;
    }
  }
  return 0;
}

bool isDefineFont(TagCode code) noexcept {
  return code == TagCode::DefineFont || code == TagCode::DefineFont2 ||
         code == TagCode::DefineFont3;
}

std::optional<Font> parseDefineFont(TagCode code, std::span<const std::uint8_t> payload,
                                    Diagnostic* diagnostic) {
  if (!isDefineFont(code)) {
    if (diagnostic != nullptr) {
      *diagnostic = Diagnostic{"not a DefineFont* tag", 0};
    }
    return std::nullopt;
  }

  TagParser parser{payload, "font definition"};
  Font font;
  font.version = code == TagCode::DefineFont ? FontVersion::V1
                                             : (code == TagCode::DefineFont3 ? FontVersion::V3
                                                                             : FontVersion::V2);
  font.character_id = parser.u16();

  std::size_t glyph_count = 0;
  if (font.version == FontVersion::V1) {
    // DefineFont stores no glyph count: OffsetTable[0] is the table's own size
    // in bytes, so the table holds first_offset / 2 entries.
    constexpr std::size_t kTableStart = 2;
    parser.seek(kTableStart);
    const std::uint16_t first_offset = parser.u16();
    if (first_offset < 2 || first_offset % 2 != 0) {
      if (diagnostic != nullptr) {
        *diagnostic = parser.failed() ? parser.diagnostic()
                                      : Diagnostic{"DefineFont offset table is malformed", 0};
      }
      return std::nullopt;
    }
    glyph_count = first_offset / 2;
    // Rewind: the offset table starts right after the font id.
    parser.seek(kTableStart);
  } else {
    const std::uint8_t flags = parser.u8();
    font.layout.present = (flags & 0x80) != 0;
    font.shift_jis = (flags & 0x40) != 0;
    font.small_text = (flags & 0x20) != 0;
    font.ansi = (flags & 0x10) != 0;
    font.wide_offsets = (flags & 0x08) != 0;
    font.wide_codes = (flags & 0x04) != 0;
    font.italic = (flags & 0x02) != 0;
    font.bold = (flags & 0x01) != 0;
    font.language_code = parser.u8();
    const std::uint8_t name_length = parser.u8();
    font.name = parser.fixedString(name_length);
    glyph_count = parser.u16();
  }
  if (parser.failed()) {
    if (diagnostic != nullptr) {
      *diagnostic = parser.diagnostic();
    }
    return std::nullopt;
  }
  if (glyph_count > 0xFFFF) {
    if (diagnostic != nullptr) {
      *diagnostic = Diagnostic{"font declares too many glyphs", 0};
    }
    return std::nullopt;
  }

  const std::size_t table_start = parser.position();
  std::vector<std::uint32_t> offsets;
  offsets.reserve(glyph_count + 1);
  if (font.version == FontVersion::V1) {
    // The spec appends the final glyph's end offset (NumGlyphs + 1 entries), so
    // the last entry lands exactly on the end of the payload. Flash 3/4 era
    // writers emit one start offset per glyph instead and stop there, which is
    // what leaves a single-glyph font with a two-byte table.
    for (std::size_t i = 0; i < glyph_count && !parser.failed(); ++i) {
      offsets.push_back(parser.u16());
    }
    if (!parser.failed()) {
      const auto payload_end = static_cast<std::uint32_t>(payload.size() - table_start);
      if (!offsets.empty() && offsets.back() == payload_end) {
        --glyph_count;
      } else {
        offsets.push_back(payload_end);
      }
    }
  } else {
    for (std::size_t i = 0; i <= glyph_count && !parser.failed(); ++i) {
      offsets.push_back(font.wide_offsets ? parser.u32() : parser.u16());
    }
  }
  if (parser.failed()) {
    if (diagnostic != nullptr) {
      *diagnostic = parser.diagnostic();
    }
    return std::nullopt;
  }

  font.glyphs = readGlyphs(parser, table_start, offsets);
  if (font.glyphs.size() != glyph_count) {
    if (diagnostic != nullptr) {
      *diagnostic = parser.failed() ? parser.diagnostic()
                                    : Diagnostic{"font glyph table is truncated", 0};
    }
    return std::nullopt;
  }

  // The code table follows the last glyph's outline; DefineFont has none (its
  // codes arrive later in DefineFontInfo).
  if (font.version != FontVersion::V1) {
    parser.seek(table_start + offsets.back());
    font.code_table.reserve(glyph_count);
    for (std::size_t i = 0; i < glyph_count && !parser.failed(); ++i) {
      font.code_table.push_back(font.wide_codes ? parser.u16() : parser.u8());
    }
  }

  if (font.layout.present) {
    font.layout.ascent = parser.i16();
    font.layout.descent = parser.i16();
    font.layout.leading = parser.i16();
    font.layout.advances.reserve(glyph_count);
    for (std::size_t i = 0; i < glyph_count && !parser.failed(); ++i) {
      font.layout.advances.push_back(parser.i16());
    }
    font.layout.bounds.reserve(glyph_count);
    for (std::size_t i = 0; i < glyph_count && !parser.failed(); ++i) {
      font.layout.bounds.push_back(parser.rect());
    }
    const std::uint16_t kerning_count = parser.u16();
    font.layout.kerning.reserve(kerning_count);
    for (std::size_t i = 0; i < kerning_count && !parser.failed(); ++i) {
      font.layout.kerning.push_back(KerningRecord{parser.u16(), parser.u16(), parser.i16()});
    }
  }

  if (parser.failed()) {
    if (diagnostic != nullptr) {
      *diagnostic = parser.diagnostic();
    }
    return std::nullopt;
  }
  return font;
}

std::optional<Font> parseDefineFontInfo(TagCode code, std::span<const std::uint8_t> payload,
                                        Diagnostic* diagnostic) {
  if (code != TagCode::DefineFontInfo && code != TagCode::DefineFontInfo2) {
    if (diagnostic != nullptr) {
      *diagnostic = Diagnostic{"not a DefineFontInfo* tag", 0};
    }
    return std::nullopt;
  }

  TagParser parser{payload, "font info"};
  Font font;
  font.version = FontVersion::V1;
  font.character_id = parser.u16();
  font.name = parser.cstring();
  const std::uint8_t flags = parser.u8();
  // Reserved UB[2], then ShiftJIS, ANSI, Italic, Bold, WideCodes, smallText.
  font.shift_jis = (flags & 0x20) != 0;
  font.ansi = (flags & 0x10) != 0;
  font.italic = (flags & 0x08) != 0;
  font.bold = (flags & 0x04) != 0;
  font.wide_codes = (flags & 0x02) != 0 || code == TagCode::DefineFontInfo2;
  font.small_text = (flags & 0x01) != 0;
  if (code == TagCode::DefineFontInfo2) {
    font.language_code = parser.u8();
  }
  while (!parser.failed() && parser.position() < parser.size()) {
    font.code_table.push_back(font.wide_codes ? parser.u16() : parser.u8());
  }
  if (parser.failed()) {
    if (diagnostic != nullptr) {
      *diagnostic = parser.diagnostic();
    }
    return std::nullopt;
  }
  return font;
}

std::optional<TextDefinition> parseDefineText(TagCode code, std::span<const std::uint8_t> payload,
                                              Diagnostic* diagnostic) {
  if (code != TagCode::DefineText && code != TagCode::DefineText2) {
    if (diagnostic != nullptr) {
      *diagnostic = Diagnostic{"not a DefineText* tag", 0};
    }
    return std::nullopt;
  }

  TagParser parser{payload, "text definition"};
  TextDefinition text;
  text.has_alpha = code == TagCode::DefineText2;
  text.character_id = parser.u16();
  text.bounds = parser.rect();
  text.text_matrix = parser.matrix();
  text.glyph_bits = parser.u8();
  text.advance_bits = parser.u8();

  // Record state persists across TEXTRECORDs until a later record overrides it.
  TextRun state;
  while (!parser.failed()) {
    const std::uint8_t flags = parser.u8();
    if ((flags & 0x80) == 0) {
      break;
    }
    // Bits after type/style-present/reserved: font, colour, y offset, x offset.
    const bool has_font = (flags & 0x08) != 0;
    const bool has_color = (flags & 0x04) != 0;
    const bool has_y_offset = (flags & 0x02) != 0;
    const bool has_x_offset = (flags & 0x01) != 0;
    if (has_font) {
      state.font_id = parser.u16();
    }
    if (has_color) {
      if (text.has_alpha) {
        state.color = parser.rgba();
      } else {
        const Rgb rgb = parser.rgb();
        state.color = Rgba{rgb.r, rgb.g, rgb.b, 255};
      }
    }
    if (has_x_offset) {
      state.x_offset = parser.i16();
    }
    if (has_y_offset) {
      state.y_offset = parser.i16();
    }
    // TextHeight follows the offsets, not the font id.
    if (has_font) {
      state.text_height = parser.u16();
    }

    const std::uint8_t glyph_count = parser.u8();
    if (glyph_count == 0) {
      continue;
    }
    TextRun run = state;
    run.glyphs.reserve(glyph_count);
    for (std::size_t i = 0; i < glyph_count && !parser.failed(); ++i) {
      const auto glyph_index = static_cast<std::uint16_t>(parser.ub(text.glyph_bits));
      const auto advance = parser.sb(text.advance_bits);
      run.glyphs.push_back(GlyphEntry{glyph_index, advance});
    }
    text.runs.push_back(std::move(run));
  }
  parser.align();

  if (parser.failed()) {
    if (diagnostic != nullptr) {
      *diagnostic = parser.diagnostic();
    }
    return std::nullopt;
  }
  return text;
}

std::optional<EditTextDefinition> parseDefineEditText(std::span<const std::uint8_t> payload,
                                                      Diagnostic* diagnostic) {
  TagParser parser{payload, "edit text definition"};
  EditTextDefinition edit;
  edit.character_id = parser.u16();
  edit.bounds = parser.rect();

  edit.has_text = parser.ub(1) != 0;
  edit.word_wrap = parser.ub(1) != 0;
  edit.multiline = parser.ub(1) != 0;
  edit.password = parser.ub(1) != 0;
  edit.read_only = parser.ub(1) != 0;
  edit.has_text_color = parser.ub(1) != 0;
  edit.has_max_length = parser.ub(1) != 0;
  edit.has_font = parser.ub(1) != 0;
  edit.has_font_class = parser.ub(1) != 0;
  edit.auto_size = parser.ub(1) != 0;
  edit.has_layout = parser.ub(1) != 0;
  edit.no_select = parser.ub(1) != 0;
  edit.border = parser.ub(1) != 0;
  edit.was_static = parser.ub(1) != 0;
  edit.html = parser.ub(1) != 0;
  edit.use_outlines = parser.ub(1) != 0;

  if (edit.has_font) {
    edit.font_id = parser.u16();
  }
  if (edit.has_font_class) {
    edit.font_class = parser.cstring();
  }
  if (edit.has_font) {
    edit.font_height = parser.u16();
  }
  if (edit.has_text_color) {
    edit.text_color = parser.rgba();
  }
  if (edit.has_max_length) {
    edit.max_length = parser.u16();
  }
  if (edit.has_layout) {
    edit.align = static_cast<TextAlign>(parser.u8());
    edit.left_margin = parser.u16();
    edit.right_margin = parser.u16();
    edit.indent = parser.u16();
    edit.leading = parser.i16();
  }
  if (edit.has_text) {
    edit.variable_name = parser.cstring();
    edit.initial_text = parser.cstring();
  }

  if (parser.failed()) {
    if (diagnostic != nullptr) {
      *diagnostic = parser.diagnostic();
    }
    return std::nullopt;
  }
  return edit;
}

}  // namespace swf
