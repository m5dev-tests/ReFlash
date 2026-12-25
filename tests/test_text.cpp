#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "avm/avm2/interp.h"
#include "avm/avm2/opcodes.h"
#include "avm/native/display_natives.h"
#include "avm/native/text_natives.h"
#include "core/name.h"
#include "render/displaylist.h"
#include "render/sw/backend_sw.h"
#include "render/text.h"
#include "support/abc_builder.h"
#include "support/swf_builder.h"
#include "swf/reader.h"
#include "swf/text_tags.h"

namespace {

int g_failures = 0;

void check(bool passed, const char* expression, int line) {
  if (!passed) {
    std::fprintf(stderr, "  FAIL (line %d): %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using reflash::Atom;
using reflash::Rgba8;
using reflash::Surface;
using reflash::avm2::Op;
using reflash::avm2::Vm;
using reflash::test::AbcBuilder;
using reflash::test::BitWriter;
using reflash::test::Code;

constexpr Rgba8 kRed{255, 0, 0, 255};

bool near(int value, int expected, int tolerance = 2) {
  return std::abs(value - expected) <= tolerance;
}

/// Bounding box of pixels that are not fully transparent.
struct InkBox {
  int min_x{-1};
  int min_y{-1};
  int max_x{-1};
  int max_y{-1};

  bool empty() const { return min_x < 0; }
  int width() const { return empty() ? 0 : max_x - min_x + 1; }
  int height() const { return empty() ? 0 : max_y - min_y + 1; }
};

InkBox inkBox(const Surface& surface) {
  InkBox box;
  for (int y = 0; y < surface.height(); ++y) {
    for (int x = 0; x < surface.width(); ++x) {
      if (surface.getPixel(x, y).a == 0) {
        continue;
      }
      if (box.min_x < 0 || x < box.min_x) {
        box.min_x = x;
      }
      if (box.min_y < 0 || y < box.min_y) {
        box.min_y = y;
      }
      box.max_x = std::max(box.max_x, x);
      box.max_y = std::max(box.max_y, y);
    }
  }
  return box;
}

/// Ink box restricted to pixels whose colour matches `colour`.
InkBox inkBoxOfColour(const Surface& surface, Rgba8 colour, int tolerance = 24) {
  InkBox box;
  for (int y = 0; y < surface.height(); ++y) {
    for (int x = 0; x < surface.width(); ++x) {
      const Rgba8 pixel = surface.getPixel(x, y);
      if (pixel.a < 32 || std::abs(pixel.r - colour.r) > tolerance ||
          std::abs(pixel.g - colour.g) > tolerance || std::abs(pixel.b - colour.b) > tolerance) {
        continue;
      }
      if (box.min_x < 0 || x < box.min_x) {
        box.min_x = x;
      }
      if (box.min_y < 0 || y < box.min_y) {
        box.min_y = y;
      }
      box.max_x = std::max(box.max_x, x);
      box.max_y = std::max(box.max_y, y);
    }
  }
  return box;
}

// --- SWF writers for font/text tags ---------------------------------------

/// One glyph: a filled rectangle. Glyph outlines start with the fill/line bit
/// counts byte, then plain shape records.
std::vector<std::uint8_t> glyphRectangle(std::int32_t x0, std::int32_t y0, std::int32_t x1,
                                         std::int32_t y1) {
  BitWriter writer;
  writer.ub(4, 1);  // one fill style
  writer.ub(4, 0);  // no line styles
  const auto move_bits =
      std::max({BitWriter::requiredBits(x0), BitWriter::requiredBits(y0), 1u});
  writer.ub(1, 0);  // not an edge
  writer.ub(1, 0);  // StateNewStyles
  writer.ub(1, 0);  // StateLineStyle
  writer.ub(1, 0);  // StateFillStyle1
  writer.ub(1, 1);  // StateFillStyle0
  writer.ub(1, 1);  // StateMoveTo
  writer.ub(5, move_bits);
  writer.sb(move_bits, x0);
  writer.sb(move_bits, y0);
  writer.ub(1, 1);  // FillStyle0 = 1

  const auto edge = [&writer](std::int32_t dx, std::int32_t dy) {
    const unsigned bits =
        std::max({BitWriter::requiredBits(dx), BitWriter::requiredBits(dy), 1u});
    writer.ub(1, 1);  // edge
    writer.ub(1, 1);  // straight
    writer.ub(4, bits > 2 ? bits - 2 : 0);
    writer.ub(1, 1);  // general line
    writer.sb(bits > 2 ? bits : 2, dx);
    writer.sb(bits > 2 ? bits : 2, dy);
  };
  edge(x1 - x0, 0);
  edge(0, y1 - y0);
  edge(-(x1 - x0), 0);
  edge(0, -(y1 - y0));
  writer.ub(1, 0);  // EndShapeRecord
  writer.ub(5, 0);
  return writer.take();
}

struct FontSpec {
  std::uint16_t font_id{1};
  std::string name{"TestFont"};
  std::vector<std::vector<std::uint8_t>> glyphs;
  std::vector<std::uint16_t> codes;
  std::vector<std::int16_t> advances;
  std::int16_t ascent{800};
  std::int16_t descent{200};
  std::int16_t leading{0};
  bool bold{false};
  bool italic{false};
  bool layout{true};
};

/// DefineFont2 (tag 48) / DefineFont3 (tag 75) payload.
std::vector<std::uint8_t> tagDefineFont2(const FontSpec& spec, bool font3) {
  BitWriter writer;
  writer.u16(spec.font_id);
  std::uint8_t flags = 0x04;  // wide codes
  if (spec.layout) {
    flags |= 0x80;
  }
  if (spec.bold) {
    flags |= 0x01;
  }
  if (spec.italic) {
    flags |= 0x02;
  }
  writer.u8(flags);
  writer.u8(0);  // language
  writer.u8(static_cast<std::uint8_t>(spec.name.size()));
  writer.append(std::span<const std::uint8_t>{
      reinterpret_cast<const std::uint8_t*>(spec.name.data()), spec.name.size()});
  writer.u16(static_cast<std::uint16_t>(spec.glyphs.size()));

  const std::size_t table_start = writer.data().size();
  const std::size_t table_bytes = (spec.glyphs.size() + 1) * 2;
  std::size_t offset = table_bytes;
  for (std::size_t i = 0; i < spec.glyphs.size(); ++i) {
    writer.u16(static_cast<std::uint16_t>(offset));
    offset += spec.glyphs[i].size();
  }
  writer.u16(static_cast<std::uint16_t>(offset));
  (void)table_start;
  for (const auto& glyph : spec.glyphs) {
    writer.append(glyph);
  }
  for (const auto code : spec.codes) {
    writer.u16(code);
  }
  if (spec.layout) {
    writer.u16(static_cast<std::uint16_t>(spec.ascent));
    writer.u16(static_cast<std::uint16_t>(spec.descent));
    writer.u16(static_cast<std::uint16_t>(spec.leading));
    for (const auto advance : spec.advances) {
      writer.u16(static_cast<std::uint16_t>(advance));
    }
    for (std::size_t i = 0; i < spec.glyphs.size(); ++i) {
      // Glyph bounds in font units; not used by the renderer.
      writer.ub(5, 1);
      writer.sb(1, 0);
      writer.sb(1, 0);
      writer.sb(1, 0);
      writer.sb(1, 0);
      writer.align();
    }
    writer.u16(0);  // no kerning
  }

  std::vector<std::uint8_t> tags;
  reflash::test::appendTag(tags, font3 ? swf::TagCode::DefineFont3 : swf::TagCode::DefineFont2,
                           writer.data());
  return tags;
}

/// DefineFont (tag 10) with 16-bit offsets and no layout, plus its DefineFontInfo.
///
/// `legacy_table` writes the Flash 3/4 form: one start offset per glyph and no
/// trailing end offset, which is what real 1999-era generators emitted.
std::vector<std::uint8_t> tagDefineFontV1(const FontSpec& spec, std::string_view name,
                                          bool legacy_table = false) {
  BitWriter writer;
  writer.u16(spec.font_id);
  const std::size_t table_bytes = (spec.glyphs.size() + (legacy_table ? 0 : 1)) * 2;
  std::size_t offset = table_bytes;
  for (std::size_t i = 0; i < spec.glyphs.size(); ++i) {
    writer.u16(static_cast<std::uint16_t>(offset));
    offset += spec.glyphs[i].size();
  }
  if (!legacy_table) {
    writer.u16(static_cast<std::uint16_t>(offset));
  }
  for (const auto& glyph : spec.glyphs) {
    writer.append(glyph);
  }
  std::vector<std::uint8_t> tags;
  reflash::test::appendTag(tags, swf::TagCode::DefineFont, writer.data());

  BitWriter info;
  info.u16(spec.font_id);
  for (const char ch : name) {
    info.u8(static_cast<std::uint8_t>(ch));
  }
  info.u8(0);
  info.u8(0x02);  // WideCodes
  for (const auto code : spec.codes) {
    info.u16(code);
  }
  reflash::test::appendTag(tags, swf::TagCode::DefineFontInfo, info.data());
  return tags;
}

struct TextRunSpec {
  std::uint16_t font_id{1};
  std::uint16_t text_height{400};
  swf::Rgba color{255, 0, 0, 255};
  std::int32_t x_offset{0};
  std::int32_t y_offset{0};
  /// Style flags to emit: font, colour, x offset, y offset.
  bool emit_font{true};
  bool emit_color{true};
  bool emit_x{true};
  bool emit_y{true};
  std::vector<std::pair<std::uint16_t, std::int32_t>> glyphs;
};

/// DefineText (tag 11) / DefineText2 (tag 33) payload.
std::vector<std::uint8_t> tagDefineText(std::uint16_t character_id, const swf::Rect& bounds,
                                        const std::vector<TextRunSpec>& runs, bool text2,
                                        const swf::Matrix& text_matrix = swf::Matrix{}) {
  BitWriter writer;
  writer.u16(character_id);
  writer.rect(bounds);
  writer.matrix(text_matrix);
  writer.u8(16);  // GlyphBits
  writer.u8(16);  // AdvanceBits

  for (const auto& run : runs) {
    // TypeFlag, StyleFlagsPresent, reserved[2], HasFont, HasColor, HasYOffset,
    // HasXOffset.
    writer.ub(1, 1);
    writer.ub(1, 0);
    writer.ub(2, 0);
    writer.ub(1, run.emit_font ? 1 : 0);
    writer.ub(1, run.emit_color ? 1 : 0);
    writer.ub(1, run.emit_y ? 1 : 0);
    writer.ub(1, run.emit_x ? 1 : 0);
    if (run.emit_font) {
      writer.u16(run.font_id);
    }
    if (run.emit_color) {
      if (text2) {
        writer.rgba(run.color);
      } else {
        writer.u8(run.color.r);
        writer.u8(run.color.g);
        writer.u8(run.color.b);
      }
    }
    if (run.emit_x) {
      writer.u16(static_cast<std::uint16_t>(run.x_offset));
    }
    if (run.emit_y) {
      writer.u16(static_cast<std::uint16_t>(run.y_offset));
    }
    if (run.emit_font) {
      writer.u16(run.text_height);
    }
    writer.u8(static_cast<std::uint8_t>(run.glyphs.size()));
    for (const auto& [index, advance] : run.glyphs) {
      writer.ub(16, index);
      writer.sb(16, advance);
    }
  }
  writer.ub(1, 0);  // end of records
  writer.ub(5, 0);
  writer.align();

  std::vector<std::uint8_t> tags;
  reflash::test::appendTag(tags, text2 ? swf::TagCode::DefineText2 : swf::TagCode::DefineText,
                           writer.data());
  return tags;
}

struct EditTextSpec {
  std::uint16_t character_id{5};
  swf::Rect bounds{0, 1000, 0, 1000};
  bool word_wrap{false};
  bool multiline{false};
  bool border{false};
  bool use_outlines{false};
  bool has_font{false};
  std::uint16_t font_id{1};
  std::uint16_t font_height{200};
  swf::Rgba text_color{0, 0, 0, 255};
  bool has_layout{false};
  std::uint8_t align{0};
  std::string variable_name{"field"};
  std::string initial_text;
};

/// DefineEditText (tag 37) payload.
std::vector<std::uint8_t> tagDefineEditText(const EditTextSpec& spec) {
  BitWriter writer;
  writer.u16(spec.character_id);
  writer.rect(spec.bounds);
  writer.ub(1, 1);  // HasText
  writer.ub(1, spec.word_wrap ? 1 : 0);
  writer.ub(1, spec.multiline ? 1 : 0);
  writer.ub(1, 0);  // Password
  writer.ub(1, 0);  // ReadOnly
  writer.ub(1, 1);  // HasTextColor
  writer.ub(1, 0);  // HasMaxLength
  writer.ub(1, spec.has_font ? 1 : 0);
  writer.ub(1, 0);  // HasFontClass
  writer.ub(1, 0);  // AutoSize
  writer.ub(1, spec.has_layout ? 1 : 0);
  writer.ub(1, 0);  // NoSelect
  writer.ub(1, spec.border ? 1 : 0);
  writer.ub(1, 0);  // WasStatic
  writer.ub(1, 0);  // HTML
  writer.ub(1, spec.use_outlines ? 1 : 0);
  if (spec.has_font) {
    writer.u16(spec.font_id);
  }
  if (spec.has_font) {
    writer.u16(spec.font_height);
  }
  writer.rgba(spec.text_color);
  if (spec.has_layout) {
    writer.u8(spec.align);
    writer.u16(0);  // left margin
    writer.u16(0);  // right margin
    writer.u16(0);  // indent
    writer.u16(0);  // leading
  }
  for (const char ch : spec.variable_name) {
    writer.u8(static_cast<std::uint8_t>(ch));
  }
  writer.u8(0);
  for (const char ch : spec.initial_text) {
    writer.u8(static_cast<std::uint8_t>(ch));
  }
  writer.u8(0);

  std::vector<std::uint8_t> tags;
  reflash::test::appendTag(tags, swf::TagCode::DefineEditText, writer.data());
  return tags;
}

std::vector<std::uint8_t> placeObject2(std::uint16_t character_id, std::uint16_t depth,
                                      std::int32_t translate_y_twips = 0) {
  BitWriter writer;
  swf::Matrix placement;
  placement.translate_y = translate_y_twips;
  const bool has_matrix = translate_y_twips != 0;
  writer.u8(static_cast<std::uint8_t>(0x02 | (has_matrix ? 0x04 : 0x00)));
  writer.u16(depth);
  writer.u16(character_id);
  if (has_matrix) {
    writer.matrix(placement);
  }
  std::vector<std::uint8_t> tags;
  reflash::test::appendTag(tags, swf::TagCode::PlaceObject2, writer.data());
  return tags;
}

std::vector<std::uint8_t> concat(std::initializer_list<std::vector<std::uint8_t>> parts) {
  std::vector<std::uint8_t> out;
  for (const auto& part : parts) {
    out.insert(out.end(), part.begin(), part.end());
  }
  return out;
}

const swf::Rect kStage{0, 2000, 0, 1000};  // 100 x 50 pixels

FontSpec squareFont(std::uint16_t font_id, std::int32_t size, std::int32_t advance) {
  FontSpec spec;
  spec.font_id = font_id;
  spec.glyphs = {glyphRectangle(0, -size, (size * 3) / 4, 0)};
  spec.codes = {'A'};
  spec.advances = {static_cast<std::int16_t>(advance)};
  return spec;
}

// --- tests -----------------------------------------------------------------

void testDefineFont2Parsing() {
  std::printf("DefineFont2 parsing\n");
  FontSpec spec = squareFont(1, 800, 900);
  spec.codes = {'A', 'B'};
  spec.glyphs.push_back(glyphRectangle(0, -800, 600, 0));
  spec.advances.push_back(900);
  spec.bold = true;

  const auto tags = tagDefineFont2(spec, false);
  swf::TagWalker walker{tags};
  const auto tag = walker.next();
  CHECK(tag && tag->code == swf::TagCode::DefineFont2);
  const auto font = swf::parseDefineFont(swf::TagCode::DefineFont2, walker.payload(*tag));
  CHECK(font.has_value());
  if (!font) {
    return;
  }
  CHECK(font->character_id == 1);
  CHECK(font->version == swf::FontVersion::V2);
  CHECK(font->name == "TestFont");
  CHECK(font->bold);
  CHECK(!font->italic);
  CHECK(font->emSquare() == 1024);
  CHECK(font->glyphCount() == 2);
  CHECK(font->code_table.size() == 2);
  CHECK(font->code_table[0] == 'A');
  CHECK(font->code_table[1] == 'B');
  CHECK(font->layout.present);
  CHECK(font->layout.ascent == 800);
  CHECK(font->layout.advances.size() == 2);
  CHECK(font->layout.advances[0] == 900);
  CHECK(font->glyphForCode('B').value_or(99) == 1);
  CHECK(!font->glyphForCode('Z').has_value());
  // The glyph outlines are real shapes with sane bounds.
  CHECK(font->glyphs[0].bounds.height() == 800);
  CHECK(font->glyphs[0].bounds.width() == 600);
}

void testDefineFont3EmSquare() {
  std::printf("DefineFont3 EM square\n");
  FontSpec spec = squareFont(2, 16000, 17000);
  const auto tags = tagDefineFont2(spec, true);
  swf::TagWalker walker{tags};
  const auto tag = walker.next();
  const auto font = swf::parseDefineFont(swf::TagCode::DefineFont3, walker.payload(*tag));
  CHECK(font.has_value());
  if (!font) {
    return;
  }
  CHECK(font->version == swf::FontVersion::V3);
  CHECK(font->emSquare() == 20480);
  CHECK(font->glyphCount() == 1);
  CHECK(font->glyphs[0].bounds.height() == 16000);
}

void testDefineFontInfoMerge() {
  std::printf("DefineFont + DefineFontInfo merge\n");
  FontSpec spec = squareFont(3, 800, 900);
  const auto tags = tagDefineFontV1(spec, "Legacy");
  swf::TagWalker walker{tags};
  auto font_tag = walker.next();
  auto font = swf::parseDefineFont(swf::TagCode::DefineFont, walker.payload(*font_tag));
  CHECK(font.has_value());
  if (!font) {
    return;
  }
  CHECK(font->emSquare() == 1024);
  CHECK(font->glyphCount() == 1);
  CHECK(font->code_table.empty());

  auto info_tag = walker.next();
  CHECK(info_tag && info_tag->code == swf::TagCode::DefineFontInfo);
  const auto info = swf::parseDefineFontInfo(swf::TagCode::DefineFontInfo,
                                             walker.payload(*info_tag));
  CHECK(info.has_value());
  if (!info) {
    return;
  }
  CHECK(info->name == "Legacy");
  CHECK(info->code_table.size() == 1);
  CHECK(info->code_table[0] == 'A');

  reflash::CharacterDictionary dictionary;
  dictionary.addFont(*font);
  dictionary.mergeFontInfo(*info);
  const swf::Font* merged = dictionary.findFont(3);
  CHECK(merged != nullptr);
  CHECK(merged != nullptr && merged->name == "Legacy");
  CHECK(merged != nullptr && merged->glyphForCode('A').value_or(99) == 0);
}

void testDefineFontV1LegacyTable() {
  std::printf("DefineFont offset table without a trailing end offset\n");
  FontSpec single = squareFont(7, 800, 900);
  {
    const auto tags = tagDefineFontV1(single, "Single", true);
    swf::TagWalker walker{tags};
    const auto tag = walker.next();
    const auto font = swf::parseDefineFont(swf::TagCode::DefineFont, walker.payload(*tag));
    CHECK(font.has_value());
    CHECK(font && font->glyphCount() == 1);
    CHECK(font && font->glyphs.size() == 1);
  }

  FontSpec pair = squareFont(9, 800, 900);
  pair.glyphs.push_back(glyphRectangle(0, -400, 300, 0));
  pair.codes.push_back('B');
  pair.advances.push_back(500);
  {
    const auto tags = tagDefineFontV1(pair, "Pair", true);
    swf::TagWalker walker{tags};
    const auto tag = walker.next();
    const auto font = swf::parseDefineFont(swf::TagCode::DefineFont, walker.payload(*tag));
    CHECK(font.has_value());
    CHECK(font && font->glyphCount() == 2);
    // The last glyph runs to the end of the tag, so its outline must be present.
    CHECK(font && font->glyphs.size() == 2 && font->glyphs[1].bounds.width() == 300);
  }
}

void testDefineTextParsing() {
  std::printf("DefineText parsing\n");
  TextRunSpec run;
  run.glyphs = {{0, 800}, {0, 800}};
  const auto tags = tagDefineText(7, swf::Rect{0, 1000, 0, 500}, {run}, false);
  swf::TagWalker walker{tags};
  const auto tag = walker.next();
  const auto text = swf::parseDefineText(swf::TagCode::DefineText, walker.payload(*tag));
  CHECK(text.has_value());
  if (!text) {
    return;
  }
  CHECK(text->character_id == 7);
  CHECK(!text->has_alpha);
  CHECK(text->runs.size() == 1);
  CHECK(text->glyphCount() == 2);
  CHECK(text->runs[0].font_id == 1);
  CHECK(text->runs[0].text_height == 400);
  CHECK(text->runs[0].color.r == 255);
  CHECK(text->runs[0].glyphs[0].advance == 800);
  CHECK(text->bounds.width() == 1000);
}

void testStaticTextRendersInk() {
  std::printf("static text renders glyph ink\n");
  FontSpec font = squareFont(1, 800, 800);
  TextRunSpec run;
  run.glyphs = {{0, 800}};
  // y_offset places the baseline; the 15.6 px glyph hangs one ascent above it,
  // so a 16 px baseline puts the ink at y 0..16 inside the 25 px box.
  run.y_offset = 320;
  // 50 x 25 pixels; the glyph is 15.6 px tall.
  const auto tags = concat({tagDefineFont2(font, false),
                            tagDefineText(10, swf::Rect{0, 1000, 0, 500}, {run}, false),
                            placeObject2(10, 1), reflash::test::tagShowFrame()});
  const auto movie_bytes = reflash::test::buildMovie(kStage, 24.0f, 1, tags);
  const auto reader = swf::Reader::open(movie_bytes);
  CHECK(reader.has_value());
  if (!reader) {
    return;
  }
  const auto movie = reflash::buildMovieDefinition(*reader);
  CHECK(movie.has_value());
  if (!movie) {
    return;
  }
  CHECK(movie->characters.fontCount() == 1);
  CHECK(movie->characters.textCount() == 1);

  reflash::Stage stage(*movie);
  reflash::BackendSW backend;
  stage.render(backend);
  const InkBox box = inkBox(stage.surface());
  CHECK(!box.empty());
  // Ink is red, ~12 px wide and ~16 px tall starting at the left edge.
  const InkBox red = inkBoxOfColour(stage.surface(), kRed);
  CHECK(!red.empty());
  CHECK(near(red.height(), 16, 2));
  CHECK(near(red.width(), 12, 2));
  CHECK(near(red.min_x, 0, 2));
  CHECK(near(red.min_y, 0, 3));
}

/// Regression: glyph ink above the baseline must not be clipped away when the
/// baseline sits at the top of the box (y_offset 0).
void testStaticTextLineTopKeepsInk() {
  std::printf("static text keeps ink above the baseline\n");
  FontSpec font = squareFont(1, 800, 800);
  TextRunSpec run;
  run.glyphs = {{0, 800}};
  run.y_offset = 0;
  // Placed 50 px down so the overhanging ink stays inside the stage.
  const auto tags = concat({tagDefineFont2(font, false),
                            tagDefineText(10, swf::Rect{0, 1000, 0, 500}, {run}, false),
                            placeObject2(10, 1, 1000), reflash::test::tagShowFrame()});
  const auto movie_bytes = reflash::test::buildMovie(kStage, 24.0f, 1, tags);
  const auto reader = swf::Reader::open(movie_bytes);
  CHECK(reader.has_value());
  if (!reader) {
    return;
  }
  const auto movie = reflash::buildMovieDefinition(*reader);
  CHECK(movie.has_value());
  if (!movie) {
    return;
  }
  reflash::Stage stage(*movie);
  reflash::BackendSW backend;
  stage.render(backend);
  const InkBox red = inkBoxOfColour(stage.surface(), kRed);
  CHECK(!red.empty());
  // The whole 15.6 px glyph is drawn, hanging above the zero baseline.
  CHECK(near(red.height(), 16, 2));
  CHECK(near(red.min_y, 34, 3));
}

void testStaticTextAdvances() {
  std::printf("static text honours glyph advances\n");
  FontSpec font = squareFont(1, 800, 800);
  TextRunSpec run;
  run.glyphs = {{0, 320}, {0, 320}};
  run.y_offset = 400;
  const auto tags = concat({tagDefineFont2(font, false),
                            tagDefineText(10, swf::Rect{0, 2000, 0, 500}, {run}, false),
                            placeObject2(10, 1), reflash::test::tagShowFrame()});
  const auto movie_bytes = reflash::test::buildMovie(kStage, 24.0f, 1, tags);
  const auto reader = swf::Reader::open(movie_bytes);
  CHECK(reader.has_value());
  if (!reader) {
    return;
  }
  const auto movie = reflash::buildMovieDefinition(*reader);
  CHECK(movie.has_value());
  if (!movie) {
    return;
  }
  reflash::Stage stage(*movie);
  reflash::BackendSW backend;
  stage.render(backend);
  const InkBox red = inkBoxOfColour(stage.surface(), kRed);
  CHECK(!red.empty());
  // Two 12 px glyphs one 16 px advance apart: ink spans 12 + 16 = 28 px.
  CHECK(near(red.width(), 28, 3));
}

void testDefineText2AlphaAndFont3Scale() {
  std::printf("DefineText2 alpha + DefineFont3 scale\n");
  // A 20480-unit EM square at text height 400 must render ~16 px tall, not 1 px
  // (treating the outline as 1024 units) and not 320 px.
  FontSpec font = squareFont(4, 16000, 17000);
  TextRunSpec run;
  run.font_id = 4;
  run.text_height = 400;
  run.color = swf::Rgba{255, 0, 0, 128};
  run.glyphs = {{0, 17000}};
  run.y_offset = 400;
  const auto tags = concat({tagDefineFont2(font, true),
                            tagDefineText(11, swf::Rect{0, 2000, 0, 500}, {run}, true),
                            placeObject2(11, 1), reflash::test::tagShowFrame()});
  const auto movie_bytes = reflash::test::buildMovie(kStage, 24.0f, 1, tags);
  const auto reader = swf::Reader::open(movie_bytes);
  CHECK(reader.has_value());
  if (!reader) {
    return;
  }
  const auto movie = reflash::buildMovieDefinition(*reader);
  CHECK(movie.has_value());
  if (!movie) {
    return;
  }
  reflash::Stage stage(*movie);
  reflash::BackendSW backend;
  stage.render(backend);
  // The stage background is opaque white, so measure the glyph's own colour.
  const InkBox box = inkBoxOfColour(stage.surface(), Rgba8{255, 127, 127, 255}, 60);
  CHECK(!box.empty());
  CHECK(near(box.height(), 16, 2));
  CHECK(near(box.width(), 12, 2));
  // Half-alpha red over a white stage: alpha is preserved in the pixel.
  int alpha_seen = 0;
  for (int y = box.min_y; y <= box.max_y && alpha_seen == 0; ++y) {
    for (int x = box.min_x; x <= box.max_x; ++x) {
      const Rgba8 pixel = stage.surface().getPixel(x, y);
      if (pixel.r > 200 && pixel.g < 170) {
        alpha_seen = pixel.a;
        break;
      }
    }
  }
  CHECK(near(alpha_seen, 255, 8));  // flattened onto the opaque stage
}

void testDefineEditTextParsing() {
  std::printf("DefineEditText parsing\n");
  EditTextSpec spec;
  spec.word_wrap = true;
  spec.multiline = true;
  spec.border = true;
  spec.use_outlines = true;
  spec.has_font = true;
  spec.font_height = 240;
  spec.text_color = swf::Rgba{10, 20, 30, 255};
  spec.has_layout = true;
  spec.align = 2;  // center
  spec.initial_text = "Hello";
  const auto tags = tagDefineEditText(spec);
  swf::TagWalker walker{tags};
  const auto tag = walker.next();
  const auto edit = swf::parseDefineEditText(walker.payload(*tag));
  CHECK(edit.has_value());
  if (!edit) {
    return;
  }
  CHECK(edit->character_id == 5);
  CHECK(edit->word_wrap);
  CHECK(edit->multiline);
  CHECK(edit->border);
  CHECK(edit->use_outlines);
  CHECK(edit->has_font);
  CHECK(edit->font_id == 1);
  CHECK(edit->font_height == 240);
  CHECK(edit->text_color.g == 20);
  CHECK(edit->has_layout);
  CHECK(edit->align == swf::TextAlign::Center);
  CHECK(edit->variable_name == "field");
  CHECK(edit->initial_text == "Hello");
}

/// Renders one EditText definition directly through the renderer.
reflash::TextRenderResult renderEdit(const swf::EditTextDefinition& edit,
                                     std::string_view body) {
  reflash::TextRenderOptions options;
  options.force_builtin_device_font = true;
  const auto rendered = reflash::renderEditText(
      edit, body, [](std::uint16_t) { return static_cast<const swf::Font*>(nullptr); }, options);
  return rendered.value_or(reflash::TextRenderResult{});
}

/// Regression: UTF-8 bodies are laid out per codepoint, not per byte.
void testEditTextUtf8Codepoints() {
  std::printf("EditText lays out UTF-8 codepoints\n");
  swf::EditTextDefinition edit;
  edit.bounds = swf::Rect{0, 1000, 0, 1000};  // 50 x 50 pixels
  edit.font_height = 200;                     // 10 px -> 2 px cells, 8 px advance
  edit.text_color = swf::Rgba{0, 0, 0, 255};

  const InkBox ascii = inkBox(renderEdit(edit, "AB").surface);
  const InkBox wide = inkBox(renderEdit(edit, "\xE3\x81\x82\xE3\x81\x82").surface);
  CHECK(!ascii.empty());
  CHECK(!wide.empty());
  // Two codepoints occupy the same width as two ASCII characters; per-byte
  // layout would make the Japanese pair three times as wide.
  CHECK(near(wide.width(), ascii.width(), 2));
}

void testEditTextAlignment() {
  std::printf("EditText alignment\n");
  swf::EditTextDefinition edit;
  edit.bounds = swf::Rect{0, 1000, 0, 1000};  // 50 x 50 pixels
  edit.font_height = 200;                     // 10 px -> 2 px cells, 8 px advance
  edit.text_color = swf::Rgba{0, 0, 0, 255};

  edit.align = swf::TextAlign::Left;
  const InkBox left = inkBox(renderEdit(edit, "AB").surface);
  edit.align = swf::TextAlign::Center;
  const InkBox center = inkBox(renderEdit(edit, "AB").surface);
  edit.align = swf::TextAlign::Right;
  const InkBox right = inkBox(renderEdit(edit, "AB").surface);

  CHECK(!left.empty() && !center.empty() && !right.empty());
  CHECK(near(left.min_x, 0, 2));
  CHECK(near(center.min_x, 17, 3));
  CHECK(near(right.min_x, 34, 3));
  // Same text, same size, only the position changes.
  CHECK(near(left.width(), center.width(), 1));
  CHECK(near(center.width(), right.width(), 1));
}

void testEditTextWordWrap() {
  std::printf("EditText word wrap\n");
  swf::EditTextDefinition edit;
  edit.bounds = swf::Rect{0, 1000, 0, 2000};  // 50 x 100 pixels
  edit.font_height = 200;                     // 8 px advance per character
  edit.word_wrap = true;
  edit.multiline = true;
  edit.text_color = swf::Rgba{0, 0, 0, 255};

  const InkBox wrapped = inkBox(renderEdit(edit, "AAAA BBBB CCCC").surface);
  CHECK(!wrapped.empty());
  // Three words of 32 px cannot share a 50 px line: at least two lines.
  CHECK(wrapped.height() > 10);
  CHECK(wrapped.width() <= 50);

  edit.word_wrap = false;
  const InkBox single = inkBox(renderEdit(edit, "AAAA BBBB CCCC").surface);
  CHECK(!single.empty());
  CHECK(single.height() < wrapped.height());
}

void testEditTextBorder() {
  std::printf("EditText border and background\n");
  swf::EditTextDefinition edit;
  edit.bounds = swf::Rect{0, 400, 0, 400};  // 20 x 20 pixels
  edit.font_height = 200;
  edit.text_color = swf::Rgba{0, 0, 0, 255};
  reflash::EditTextObject object(0, edit);
  object.setBorder(true);
  object.setBorderColor(Rgba8{0, 0, 255, 255});
  object.setText("A");

  reflash::CharacterDictionary characters;
  const reflash::TextRenderResult* rendered = object.textRender(1.0f, characters);
  CHECK(rendered != nullptr);
  if (rendered == nullptr) {
    return;
  }
  const Rgba8 corner = rendered->surface.getPixel(0, 0);
  CHECK(corner.b > 200 && corner.r < 60);
  CHECK(rendered->surface.getPixel(10, 0).b > 200);  // top edge
  CHECK(rendered->surface.getPixel(10, 10).a == 0);  // interior stays clear
}

void testTextFieldNatives() {
  std::printf("TextField/TextFormat natives\n");
  const auto tags = reflash::test::tagShowFrame();
  const auto movie_bytes = reflash::test::buildMovie(kStage, 24.0f, 1, tags);
  const auto reader = swf::Reader::open(movie_bytes);
  CHECK(reader.has_value());
  if (!reader) {
    return;
  }
  const auto movie = reflash::buildMovieDefinition(*reader);
  CHECK(movie.has_value());
  if (!movie) {
    return;
  }

  AbcBuilder builder;
  const std::uint32_t text_field = builder.qname("TextField");
  const std::uint32_t text_format = builder.qname("TextFormat");
  const std::uint32_t root_name = builder.qname("root");
  const std::uint32_t trace_name = builder.qname("trace");
  const std::uint32_t add_child = builder.qname("addChild");
  const std::uint32_t text_prop = builder.qname("text");
  const std::uint32_t colour_prop = builder.qname("textColor");
  const std::uint32_t width_prop = builder.qname("width");
  const std::uint32_t set_format = builder.qname("setTextFormat");
  const std::uint32_t append_text = builder.qname("appendText");
  const std::uint32_t size_prop = builder.qname("size");
  const std::uint32_t align_prop = builder.qname("align");
  const std::uint32_t red = builder.addDouble(16711680.0);  // 0xFF0000
  const std::uint32_t big_text = builder.addString("HI");
  const std::uint32_t tail_text = builder.addString("!");
  const std::uint32_t centre = builder.addString("center");

  Code code;
  // var tf = new TextField();
  code.getLex(text_field).op(Op::Construct).u30(0);
  code.op(Op::SetLocal).u30(1);
  // tf.text = "HI"; tf.textColor = 0xFF0000;
  code.op(Op::GetLocal).u30(1).s(big_text).setProp(text_prop);
  code.op(Op::GetLocal).u30(1).d(red).setProp(colour_prop);
  // tf.width = 40; tf.height = 20;
  code.op(Op::GetLocal).u30(1).d(builder.addDouble(40.0)).setProp(width_prop);
  code.op(Op::GetLocal).u30(1).imm(20).setProp(builder.qname("height"));
  // tf.appendText("!");
  code.op(Op::GetLocal).u30(1).s(tail_text).callPropVoid(append_text, 1);
  // var fmt = new TextFormat(); fmt.size = 10; fmt.align = "center";
  code.getLex(text_format).op(Op::Construct).u30(0);
  code.op(Op::SetLocal).u30(2);
  code.op(Op::GetLocal).u30(2).imm(10).setProp(size_prop);
  code.op(Op::GetLocal).u30(2).s(centre).setProp(align_prop);
  code.op(Op::GetLocal).u30(1).op(Op::GetLocal).u30(2).callPropVoid(set_format, 1);
  // root.addChild(tf);
  code.getLex(root_name).op(Op::GetLocal).u30(1).callPropVoid(add_child, 1);
  // trace(tf.text);
  code.op(Op::FindPropStrict).u30(trace_name);
  code.op(Op::GetLocal).u30(1).getProp(text_prop);
  code.callPropVoid(trace_name, 1);
  // trace(tf.textColor);
  code.op(Op::FindPropStrict).u30(trace_name);
  code.op(Op::GetLocal).u30(1).getProp(colour_prop);
  code.callPropVoid(trace_name, 1);
  code.op(Op::ReturnVoid);
  builder.addScript({builder.addMethod({0, 16, 3, code.bytes, {}}), {}});
  const auto abc_bytes = builder.build();
  swf::Diagnostic diagnostic;
  const auto abc_file = swf::AbcFile::parse(abc_bytes, &diagnostic);
  CHECK(abc_file.has_value());
  if (!abc_file) {
    std::fprintf(stderr, "  abc parse failed: %s\n", diagnostic.message.c_str());
    return;
  }

  std::vector<std::string> traced;
  reflash::Stage stage(*movie);
  reflash::avm2::Vm vm(*abc_file);
  vm.setTraceSink([&traced](std::string_view line) { traced.emplace_back(line); });
  reflash::avm2::DisplayBridge bridge(vm, stage);
  bridge.install();
  reflash::avm2::TextBridge text(vm, bridge, stage);
  text.install();
  for (std::size_t i = 0; i < abc_file->scripts.size(); ++i) {
    const auto result = vm.runScript(static_cast<std::uint32_t>(i));
    CHECK(result.ok());
  }

  CHECK(text.textFieldCount() == 1);
  CHECK(text.formatCount() == 1);
  CHECK(!traced.empty());
  CHECK(!traced.empty() && traced[0] == "HI!");
  CHECK(traced.size() > 1 && traced[1] == "16711680");

  reflash::BackendSW backend;
  stage.render(backend);
  const InkBox red_ink = inkBoxOfColour(stage.surface(), kRed, 40);
  CHECK(!red_ink.empty());
  // The field is 40 x 20 px at the stage origin.
  CHECK(red_ink.max_x < 45);
  CHECK(red_ink.max_y < 25);
}

/// Exercises the FreeType device-font path when the machine has both the
/// library and a system font; the built-in font covers machines that do not.
void testSystemDeviceFontIfAvailable() {
  std::printf("system device font (skipped when unavailable)\n");
  if (!reflash::deviceFontHasFreetype()) {
    return;
  }
  swf::EditTextDefinition edit;
  edit.bounds = swf::Rect{0, 2000, 0, 800};
  edit.font_height = 320;  // 16 px
  edit.text_color = swf::Rgba{0, 0, 0, 255};
  reflash::setDeviceFontMode(reflash::DeviceFontMode::System);
  reflash::TextRenderOptions options;
  const auto rendered = reflash::renderEditText(
      edit, "Ag", [](std::uint16_t) { return static_cast<const swf::Font*>(nullptr); }, options);
  reflash::setDeviceFontMode(reflash::DeviceFontMode::Builtin);
  CHECK(rendered.has_value());
  if (!rendered) {
    return;
  }
  const InkBox box = inkBox(rendered->surface);
  CHECK(!box.empty());
  // A 16 px system face renders roughly 16 px tall ink.
  CHECK(box.height() >= 8 && box.height() <= 24);
}

void testTextFieldTextMutation() {
  std::printf("TextField text mutation re-renders\n");
  swf::EditTextDefinition edit;
  edit.bounds = swf::Rect{0, 1000, 0, 500};
  edit.font_height = 200;
  edit.text_color = swf::Rgba{255, 0, 0, 255};
  reflash::EditTextObject field(0, edit);
  field.setText("A");
  reflash::CharacterDictionary characters;

  const reflash::TextRenderResult* first = field.textRender(1.0f, characters);
  CHECK(first != nullptr);
  const std::uint32_t version_after_first = field.contentVersion();
  const int first_width = first != nullptr ? inkBox(first->surface).width() : 0;

  field.setText("AAAA");
  const reflash::TextRenderResult* second = field.textRender(1.0f, characters);
  CHECK(second != nullptr);
  CHECK(field.contentVersion() > version_after_first);
  const int second_width = second != nullptr ? inkBox(second->surface).width() : 0;
  CHECK(second_width > first_width);
}

}  // namespace

/// Regression: TEXTRECORD style flags put font at 0x08, colour at 0x04, y
/// offset at 0x02 and x offset at 0x01. A record that omits the x offset must
/// not shift the y offset into it (real files hit this: main.swf's tile
/// numbers carry only a y offset).
void testTextRecordStyleFlags() {
  std::printf("text record style flags\n");
  FontSpec font = squareFont(1, 800, 800);
  TextRunSpec run;
  run.glyphs = {{0, 800}};
  run.x_offset = 999;
  run.y_offset = 200;
  run.emit_x = false;
  const auto tags = tagDefineText(10, swf::Rect{0, 1000, 0, 500}, {run}, false);
  swf::TagWalker walker{tags};
  const auto tag = walker.next();
  CHECK(tag && tag->code == swf::TagCode::DefineText);
  const auto text = swf::parseDefineText(swf::TagCode::DefineText, walker.payload(*tag));
  CHECK(text.has_value());
  if (!text || text->runs.empty()) {
    return;
  }
  CHECK(text->runs[0].x_offset == 0);
  CHECK(text->runs[0].y_offset == 200);
  CHECK(text->runs[0].text_height == 400);
  CHECK(text->runs[0].font_id == 1);
  CHECK(text->runs[0].glyphs.size() == 1);
  (void)font;
}

/// DefineText lays glyphs out in text space and maps them with TextMatrix; the
/// tag's TextBounds already includes that matrix, so the ink must land on it.
void testStaticTextUsesTextMatrix() {
  std::printf("static text applies its text matrix\n");
  FontSpec font = squareFont(1, 800, 800);
  TextRunSpec run;
  run.glyphs = {{0, 800}};
  run.y_offset = 320;
  swf::Matrix text_matrix;
  text_matrix.translate_x = 1000;  // 50 px
  const auto tags = concat({tagDefineFont2(font, false),
                            tagDefineText(10, swf::Rect{1000, 2000, 0, 500}, {run}, false,
                                          text_matrix),
                            placeObject2(10, 1), reflash::test::tagShowFrame()});
  const auto movie_bytes = reflash::test::buildMovie(kStage, 24.0f, 1, tags);
  const auto reader = swf::Reader::open(movie_bytes);
  CHECK(reader.has_value());
  if (!reader) {
    return;
  }
  const auto movie = reflash::buildMovieDefinition(*reader);
  CHECK(movie.has_value());
  if (!movie) {
    return;
  }
  reflash::Stage stage(*movie);
  reflash::BackendSW backend;
  stage.render(backend);
  const InkBox red = inkBoxOfColour(stage.surface(), kRed);
  CHECK(!red.empty());
  CHECK(near(red.min_x, 50, 2));
  CHECK(near(red.width(), 12, 2));
  CHECK(near(red.min_y, 0, 3));
}

int main() {
  std::printf("text tests\n");
  testDefineFont2Parsing();
  testDefineFont3EmSquare();
  testDefineFontInfoMerge();
  testDefineFontV1LegacyTable();
  testDefineTextParsing();
  testStaticTextRendersInk();
  testStaticTextLineTopKeepsInk();
  testTextRecordStyleFlags();
  testStaticTextUsesTextMatrix();
  testStaticTextAdvances();
  testDefineText2AlphaAndFont3Scale();
  testDefineEditTextParsing();
  testEditTextAlignment();
  testEditTextUtf8Codepoints();
  testEditTextWordWrap();
  testEditTextBorder();
  testTextFieldNatives();
  testTextFieldTextMutation();
  testSystemDeviceFontIfAvailable();

  if (g_failures == 0) {
    std::printf("all text tests passed\n");
    return 0;
  }
  std::fprintf(stderr, "%d text test check(s) failed\n", g_failures);
  return 1;
}
