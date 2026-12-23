#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "swf/shape.h"
#include "swf/tags.h"
#include "swf/types.h"

namespace swf {

/// Which DefineFont* tag produced a font, which fixes the glyph EM square.
enum class FontVersion : std::uint8_t { V1 = 1, V2 = 2, V3 = 3 };

/// Font units per EM square: 1024 for DefineFont/DefineFont2, 20480 for
/// DefineFont3 (which stores glyphs at 20x the resolution).
constexpr std::int32_t kFontEmSquareV1 = 1024;
constexpr std::int32_t kFontEmSquareV3 = 20480;

/// Kerning pair: the adjustment applies to the advance after `code1`.
struct KerningRecord {
  std::uint16_t code1{0};
  std::uint16_t code2{0};
  std::int16_t adjustment{0};
};

/// Optional DefineFont2/3 layout block, in font units.
struct FontLayout {
  bool present{false};
  std::int16_t ascent{0};
  std::int16_t descent{0};
  std::int16_t leading{0};
  std::vector<std::int16_t> advances;
  std::vector<Rect> bounds;
  std::vector<KerningRecord> kerning;
};

/// A font character: glyph outlines plus the code table that maps characters
/// (Unicode or ANSI) to glyph indices.
struct Font {
  std::uint16_t character_id{0};
  FontVersion version{FontVersion::V1};
  std::string name;
  bool bold{false};
  bool italic{false};
  bool shift_jis{false};
  bool ansi{false};
  bool small_text{false};
  bool wide_offsets{false};
  bool wide_codes{false};
  std::uint8_t language_code{0};
  /// Glyph outlines in font units; index == glyph index.
  std::vector<Shape> glyphs;
  /// Character code per glyph index (empty until DefineFontInfo* is seen).
  std::vector<std::uint16_t> code_table;
  FontLayout layout;

  /// Font units per EM square, per the tag version.
  std::int32_t emSquare() const noexcept {
    return version == FontVersion::V3 ? kFontEmSquareV3 : kFontEmSquareV1;
  }

  std::size_t glyphCount() const noexcept { return glyphs.size(); }

  /// Glyph index for a character code, or nullopt when the font lacks it.
  std::optional<std::uint16_t> glyphForCode(std::uint32_t code) const;

  /// Advance after `glyph_index`, in font units. Falls back to half an EM
  /// square when the font carries no layout block.
  std::int32_t advanceFor(std::uint16_t glyph_index) const;

  /// Kerning adjustment between two character codes, in font units.
  std::int16_t kerningFor(std::uint16_t code1, std::uint16_t code2) const;
};

/// One GLYPHENTRY of a TEXTRECORD.
struct GlyphEntry {
  std::uint16_t glyph_index{0};
  /// Pen advance in twips at the run's text height.
  std::int32_t advance{0};
};

/// A TEXTRECORD run: a font, colour, size and the glyphs drawn with them.
struct TextRun {
  std::uint16_t font_id{0};
  Rgba color{0, 0, 0, 255};
  /// Text height in twips.
  std::uint16_t text_height{0};
  std::int32_t x_offset{0};
  std::int32_t y_offset{0};
  std::vector<GlyphEntry> glyphs;
};

/// DefineText (11) / DefineText2 (33): static text as positioned glyph runs.
struct TextDefinition {
  std::uint16_t character_id{0};
  Rect bounds{};
  Matrix text_matrix{};
  std::uint8_t glyph_bits{0};
  std::uint8_t advance_bits{0};
  std::vector<TextRun> runs;
  /// DefineText2 records carry RGBA colours instead of RGB.
  bool has_alpha{false};

  std::size_t glyphCount() const noexcept;
};

/// Text alignment of a DefineEditText (LAYOUT.Align).
enum class TextAlign : std::uint8_t { Left = 0, Right = 1, Center = 2, Justify = 3 };

/// DefineEditText (37): a dynamic text field.
struct EditTextDefinition {
  std::uint16_t character_id{0};
  Rect bounds{};
  bool has_text{false};
  bool word_wrap{false};
  bool multiline{false};
  bool password{false};
  bool read_only{false};
  bool has_text_color{false};
  bool has_max_length{false};
  bool has_font{false};
  bool has_font_class{false};
  bool auto_size{false};
  bool has_layout{false};
  bool no_select{false};
  bool border{false};
  bool was_static{false};
  bool html{false};
  bool use_outlines{false};

  std::uint16_t font_id{0};
  std::string font_class;
  /// Font height in twips.
  std::uint16_t font_height{0};
  Rgba text_color{0, 0, 0, 255};
  std::uint16_t max_length{0};

  TextAlign align{TextAlign::Left};
  std::uint16_t left_margin{0};
  std::uint16_t right_margin{0};
  std::uint16_t indent{0};
  std::int16_t leading{0};

  std::string variable_name;
  std::string initial_text;
};

/// True for DefineFont, DefineFont2 and DefineFont3.
bool isDefineFont(TagCode code) noexcept;

/// Parses DefineFont (10), DefineFont2 (48) or DefineFont3 (75).
std::optional<Font> parseDefineFont(TagCode code, std::span<const std::uint8_t> payload,
                                    Diagnostic* diagnostic = nullptr);

/// Parses DefineFontInfo (13) or DefineFontInfo2 (62) into the font it names:
/// the caller merges name/flags/code table into the matching Font.
std::optional<Font> parseDefineFontInfo(TagCode code, std::span<const std::uint8_t> payload,
                                        Diagnostic* diagnostic = nullptr);

/// Parses DefineText (11) or DefineText2 (33).
std::optional<TextDefinition> parseDefineText(TagCode code, std::span<const std::uint8_t> payload,
                                              Diagnostic* diagnostic = nullptr);

/// Parses DefineEditText (37).
std::optional<EditTextDefinition> parseDefineEditText(std::span<const std::uint8_t> payload,
                                                      Diagnostic* diagnostic = nullptr);

}  // namespace swf
