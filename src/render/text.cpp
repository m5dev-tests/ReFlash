#include "render/text.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "render/rasterizer.h"

#if REFLASH_HAVE_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#endif

namespace reflash {
namespace {

/// Built-in device font: 3x5 glyph cells, one digit per row, where the digit is
/// a 3-bit column mask (bit 0 = rightmost pixel). Lowercase folds to uppercase
/// so a 3x5 grid stays legible; anything unmapped draws a hollow box.
constexpr std::string_view kTinyGlyphs[] = {
    "00000",  // ' '
    "02020",  // '!'
    "50500",  // '"'
    "57575",  // '#'
    "35753",  // '$'
    "52525",  // '%'
    "25757",  // '&'
    "02000",  // '\''
    "12012",  // '('
    "21021",  // ')'
    "52500",  // '*'
    "02720",  // '+'
    "00025",  // ','
    "00700",  // '-'
    "00002",  // '.'
    "12521",  // '/'
    "75557",  // '0'
    "02627",  // '1'
    "61517",  // '2'
    "61516",  // '3'
    "55744",  // '4'
    "74316",  // '5'
    "34757",  // '6'
    "71111",  // '7'
    "75757",  // '8'
    "75746",  // '9'
    "02020",  // ':'
    "02025",  // ';'
    "12521",  // '<'
    "07070",  // '='
    "52125",  // '>'
    "61402",  // '?'
    "25505",  // '@'
    "25755",  // 'A'
    "65656",  // 'B'
    "34443",  // 'C'
    "65556",  // 'D'
    "74647",  // 'E'
    "74644",  // 'F'
    "34557",  // 'G'
    "55755",  // 'H'
    "72227",  // 'I'
    "11152",  // 'J'
    "55655",  // 'K'
    "44447",  // 'L'
    "57755",  // 'M'
    "56655",  // 'N'
    "25552",  // 'O'
    "65644",  // 'P'
    "25572",  // 'Q'
    "65655",  // 'R'
    "34216",  // 'S'
    "72222",  // 'T'
    "55557",  // 'U'
    "55552",  // 'V'
    "55775",  // 'W'
    "55255",  // 'X'
    "55222",  // 'Y'
    "71247",  // 'Z'
    "62226",  // '['
    "52121",  // '\\'
    "31113",  // ']'
    "25000",  // '^'
    "00007",  // '_'
    "21000",  // '`'
};

constexpr std::string_view kUnknownGlyph = "75757";

/// Built-in glyph for a codepoint; anything outside printable ASCII shows the
/// unknown box rather than a byte's low bits.
std::string_view tinyGlyphForCode(std::uint32_t code) {
  if (code >= 'a' && code <= 'z') {
    code -= 'a' - 'A';
  }
  if (code < 32u || code > 126u) {
    return kUnknownGlyph;
  }
  return kTinyGlyphs[code - 32u];
}

/// Composites `src` onto `dst` with its top-left corner at (dx, dy).
void blitSurface(Surface& dst, const Surface& src, int dx, int dy) {
  for (int y = 0; y < src.height(); ++y) {
    const int target_y = dy + y;
    if (target_y < 0 || target_y >= dst.height()) {
      continue;
    }
    for (int x = 0; x < src.width(); ++x) {
      const int target_x = dx + x;
      if (target_x < 0 || target_x >= dst.width()) {
        continue;
      }
      dst.blendPremultiplied(target_x, target_y, src.getPremultiplied(x, y));
    }
  }
}

/// Rasterizes one glyph outline in `colour` at `glyph_scale` pixels per font
/// unit (text_height / em_square * stage scale).
std::optional<RasterResult> rasterizeGlyph(const swf::Shape& glyph, float glyph_scale,
                                           swf::Rgba colour) {
  if (!(glyph_scale > 0.0f)) {
    return std::nullopt;
  }
  swf::Shape tinted = glyph;
  for (auto& style : tinted.fill_styles) {
    style.color = colour;
  }
  RasterOptions options;
  options.scale = glyph_scale;
  return rasterizeShape(tinted, options);
}

/// Pixel size of one built-in font cell for a requested text height.
int tinyCellPixels(float font_height_px) {
  if (!(font_height_px > 0.0f)) {
    return 2;
  }
  return std::clamp(static_cast<int>(std::lround(font_height_px / 5.0f)), 1, 64);
}

#if REFLASH_HAVE_FREETYPE
/// System TTF/OTF discovered at runtime; empty when the machine has none.
/// `wide` asks for a face with Japanese coverage (CJK first, Latin as fallback).
std::string findSystemFont(bool wide) {
  static const std::array<std::string, 2> paths = [] {
    // Bundled fonts come first: the WebAssembly build has no /usr/share/fonts,
    // so tools/build_wasm.sh preloads the faces it needs under /fonts.
    static const char* const bundled_latin[] = {
        "/fonts/DejaVuSans.ttf",
        "/fonts/LiberationSans-Regular.ttf",
    };
    static const char* const bundled_cjk[] = {
        "/fonts/NotoSansCJK-Regular.ttc",
        "/fonts/NotoSansCJKjp-Regular.otf",
        "/fonts/DroidSansFallbackFull.ttf",
        "/fonts/DejaVuSans.ttf",
    };
    static const char* const latin[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/System/Library/Fonts/Helvetica.ttc",
    };
    static const char* const cjk[] = {
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/opentype/noto/NotoSansCJKjp-Regular.otf",
        "/usr/share/fonts/opentype/noto/NotoSerifCJK-Regular.ttc",
        "/usr/share/fonts/truetype/fonts-japanese-gothic.ttf",
        "/usr/share/fonts/opentype/ipafont-gothic/ipag.ttf",
        "/usr/share/fonts/truetype/ipafont-gothic/ipag.ttf",
        "/usr/share/fonts/truetype/vlgothic/VL-Gothic-Regular.ttf",
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
    };
    const auto firstExisting = [](const char* const* begin, const char* const* end) {
      for (const char* const* candidate = begin; candidate != end; ++candidate) {
        std::error_code error;
        if (std::filesystem::exists(*candidate, error) && !error) {
          return std::string{*candidate};
        }
      }
      return std::string{};
    };
    std::array<std::string, 2> found{};
    found[1] = firstExisting(std::begin(bundled_cjk), std::end(bundled_cjk));
    if (found[1].empty()) {
      found[1] = firstExisting(std::begin(cjk), std::end(cjk));
    }
    found[0] = firstExisting(std::begin(bundled_latin), std::end(bundled_latin));
    if (found[0].empty()) {
      found[0] = firstExisting(std::begin(latin), std::end(latin));
    }
    return found;
  }();
  return paths[wide ? 1 : 0];
}

/// One FreeType face per pixel size, reused across frames.
struct FaceCache {
  FT_Library library{nullptr};
  FT_Face face{nullptr};
  int pixel_size{0};
  bool wide_face{false};
  bool initialised{false};
  bool usable{false};

  FaceCache() {
    initialised = FT_Init_FreeType(&library) == 0;
    usable = initialised && (!findSystemFont(false).empty() || !findSystemFont(true).empty());
  }

  ~FaceCache() {
    if (face != nullptr) {
      FT_Done_Face(face);
    }
    if (initialised) {
      FT_Done_FreeType(library);
    }
  }

  FT_Face faceFor(int pixels, bool wide) {
    if (!usable || pixels <= 0) {
      return nullptr;
    }
    if (face != nullptr && pixel_size == pixels && wide_face == wide) {
      return face;
    }
    if (face != nullptr) {
      FT_Done_Face(face);
      face = nullptr;
    }
    const std::string path = findSystemFont(wide);
    if (path.empty() || FT_New_Face(library, path.c_str(), 0, &face) != 0) {
      face = nullptr;
      usable = false;
      return nullptr;
    }
    if (FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(pixels)) != 0) {
      FT_Done_Face(face);
      face = nullptr;
      usable = false;
      return nullptr;
    }
    pixel_size = pixels;
    wide_face = wide;
    return face;
  }
};

FaceCache& faceCache() {
  static FaceCache cache;
  return cache;
}
#endif

/// Decodes UTF-8 into codepoints; malformed bytes become U+FFFD so a broken
/// stream still advances instead of collapsing the line.
std::vector<std::uint32_t> decodeUtf8(std::string_view text) {
  std::vector<std::uint32_t> codes;
  codes.reserve(text.size());
  for (std::size_t i = 0; i < text.size();) {
    const auto lead = static_cast<unsigned char>(text[i]);
    std::size_t length = 0;
    std::uint32_t code = 0;
    if (lead < 0x80) {
      code = lead;
      length = 1;
    } else if ((lead & 0xE0) == 0xC0) {
      code = lead & 0x1Fu;
      length = 2;
    } else if ((lead & 0xF0) == 0xE0) {
      code = lead & 0x0Fu;
      length = 3;
    } else if ((lead & 0xF8) == 0xF0) {
      code = lead & 0x07u;
      length = 4;
    }
    bool valid = length > 0 && i + length <= text.size();
    for (std::size_t k = 1; valid && k < length; ++k) {
      const auto continuation = static_cast<unsigned char>(text[i + k]);
      if ((continuation & 0xC0) != 0x80) {
        valid = false;
      } else {
        code = (code << 6) | (continuation & 0x3Fu);
      }
    }
    if (!valid) {
      codes.push_back(0xFFFDu);
      ++i;
      continue;
    }
    codes.push_back(code);
    i += length;
  }
  return codes;
}

/// True when the body holds anything the built-in 3x5 ASCII font cannot draw.
bool needsWideChars(std::string_view text) {
  for (const char byte : text) {
    if (static_cast<unsigned char>(byte) >= 0x80) {
      return true;
    }
  }
  return false;
}

/// Full-width (CJK) codepoints advance a whole em, Latin ones about 0.6 em.
bool isWideCode(std::uint32_t code) {
  return (code >= 0x1100u && code <= 0x115Fu) || (code >= 0x2E80u && code <= 0xA4CFu) ||
         (code >= 0xAC00u && code <= 0xD7A3u) || (code >= 0xF900u && code <= 0xFAFFu) ||
         (code >= 0xFE30u && code <= 0xFE4Fu) || (code >= 0xFF00u && code <= 0xFF60u) ||
         (code >= 0xFFE0u && code <= 0xFFE6u) || code >= 0x20000u;
}

/// Everything needed to measure and draw one text body, whichever font backend
/// is in use. Measuring and drawing share it so wrapping matches the pixels.
struct TextMetrics {
  bool outlines{false};
  bool freetype{false};
  /// Prefer a CJK-capable system face (non-ASCII bodies).
  bool wide{false};
  const swf::Font* font{nullptr};
  float em{1024.0f};
  std::uint16_t height_twips{240};
  float height_px{12.0f};
  int cell_px{2};
  float line_height_px{14.0f};
  float ascent_px{10.0f};

  /// Advance after `code`, in pixels.
  float advanceFor(std::uint32_t code) const {
    if (freetype) {
      return isWideCode(code) ? height_px : height_px * 0.6f;
    }
    if (outlines && font != nullptr) {
      const auto glyph = font->glyphForCode(code);
      const auto advance = glyph ? font->advanceFor(*glyph) : font->advanceFor(0);
      return static_cast<float>(advance) * height_px / em;
    }
    return static_cast<float>(cell_px * 4);
  }

  /// Draws `ch` with its pen at `pen_px` and baseline at `baseline_px`.
  /// `bold` thickens the stroke by one pixel and `italic` shears it about the
  /// baseline, matching how Flash synthesises styles for fonts without faces.
  void draw(Surface& target, std::uint32_t code, float pen_px, float baseline_px, Rgba8 colour,
            bool bold = false, bool italic = false) const;
};

namespace {

/// Italic shear: horizontal pixels per pixel of height above the baseline.
constexpr float kItalicShear = 0.21f;

/// Composites `src` onto `dst` at (dx, dy), shifting each row by `shear` pixels
/// per pixel above `baseline_y` (italic) and by `extra_dx` (bold).
void blitSheared(Surface& dst, const Surface& src, int dx, int dy, float shear, int extra_dx,
                 int baseline_y) {
  for (int y = 0; y < src.height(); ++y) {
    const int target_y = dy + y;
    if (target_y < 0 || target_y >= dst.height()) {
      continue;
    }
    const int shift =
        extra_dx + static_cast<int>(std::lround(shear * static_cast<float>(baseline_y - target_y)));
    for (int x = 0; x < src.width(); ++x) {
      const int target_x = dx + x + shift;
      if (target_x < 0 || target_x >= dst.width()) {
        continue;
      }
      dst.blendPremultiplied(target_x, target_y, src.getPremultiplied(x, y));
    }
  }
}

}  // namespace

void TextMetrics::draw(Surface& target, std::uint32_t code, float pen_px, float baseline_px,
                       Rgba8 colour, bool bold, bool italic) const {
#if REFLASH_HAVE_FREETYPE
  if (freetype) {
    FT_Face face = faceCache().faceFor(static_cast<int>(std::lround(height_px)), wide);
    if (face != nullptr && FT_Load_Char(face, static_cast<FT_ULong>(code), FT_LOAD_RENDER) == 0) {
      const FT_GlyphSlot slot = face->glyph;
      const int left = static_cast<int>(std::lround(pen_px)) + slot->bitmap_left;
      const int top = static_cast<int>(std::lround(baseline_px)) - slot->bitmap_top;
      const int baseline_y = static_cast<int>(std::lround(baseline_px));
      const int passes = bold ? 2 : 1;
      for (int pass = 0; pass < passes; ++pass) {
        for (unsigned row = 0; row < slot->bitmap.rows; ++row) {
          const int y = top + static_cast<int>(row);
          const int shift =
              pass + (italic ? static_cast<int>(std::lround(kItalicShear *
                                                           static_cast<float>(baseline_y - y)))
                             : 0);
          for (unsigned column = 0; column < slot->bitmap.width; ++column) {
            const unsigned coverage = slot->bitmap.buffer[row * slot->bitmap.pitch + column];
            if (coverage == 0) {
              continue;
            }
            Rgba8 pixel = colour;
            pixel.a =
                static_cast<std::uint8_t>((static_cast<unsigned>(colour.a) * coverage) / 255u);
            target.blendPixel(left + shift + static_cast<int>(column), y, pixel);
          }
        }
      }
      return;
    }
    // A failed face falls through to the built-in font below.
  }
#endif
  if (outlines && font != nullptr) {
    const auto glyph = font->glyphForCode(code);
    if (!glyph || *glyph >= font->glyphs.size() || height_twips == 0) {
      return;
    }
    const float glyph_scale = height_px / em;
    const auto raster =
        rasterizeGlyph(font->glyphs[*glyph], glyph_scale, swf::Rgba{colour.r, colour.g, colour.b,
                                                                    colour.a});
    if (!raster || raster->surface.empty()) {
      return;
    }
    const float units_to_px = glyph_scale / swf::kTwipsPerPixel;
    const int dx = static_cast<int>(std::lround(
        pen_px + static_cast<float>(raster->bounds.xmin) * units_to_px));
    const int dy = static_cast<int>(std::lround(
        baseline_px + static_cast<float>(raster->bounds.ymin) * units_to_px));
    const int baseline_y = static_cast<int>(std::lround(baseline_px));
    const float shear = italic ? kItalicShear : 0.0f;
    blitSheared(target, raster->surface, dx, dy, shear, 0, baseline_y);
    if (bold) {
      blitSheared(target, raster->surface, dx, dy, shear, 1, baseline_y);
    }
    return;
  }

  // Built-in 3x5 pixel font: 5 rows of cells sitting on the baseline.
  const std::string_view glyph = tinyGlyphForCode(code);
  const int left = static_cast<int>(std::lround(pen_px));
  const int top = static_cast<int>(std::lround(baseline_px)) - cell_px * 5;
  const int baseline_y = static_cast<int>(std::lround(baseline_px));
  const int passes = bold ? 2 : 1;
  for (int pass = 0; pass < passes; ++pass) {
    for (int row = 0; row < 5; ++row) {
      const unsigned mask = static_cast<unsigned>(glyph[static_cast<std::size_t>(row)] - '0');
      for (int column = 0; column < 3; ++column) {
        // The masks are written with bit 0 on the right, so read them mirrored.
        if ((mask & (1u << (2 - column))) == 0) {
          continue;
        }
        for (int y = 0; y < cell_px; ++y) {
          const int pixel_y = top + row * cell_px + y;
          const int shift =
              pass + (italic ? static_cast<int>(std::lround(
                                   kItalicShear * static_cast<float>(baseline_y - pixel_y)))
                             : 0);
          for (int x = 0; x < cell_px; ++x) {
            target.blendPixel(left + shift + column * cell_px + x, pixel_y, colour);
          }
        }
      }
    }
  }
}

/// Builds the metrics for `edit`, choosing embedded outlines, FreeType or the
/// built-in font in that order of preference.
TextMetrics metricsFor(const swf::EditTextDefinition& edit, const FontLookup& fonts,
                       const TextRenderOptions& options, bool wide) {
  TextMetrics metrics;
  metrics.wide = wide;
  const float px_per_twip = options.scale / swf::kTwipsPerPixel;
  metrics.height_twips = edit.font_height > 0 ? edit.font_height : 240;
  metrics.height_px = static_cast<float>(metrics.height_twips) * px_per_twip;
  const swf::Font* font =
      edit.has_font && fonts != nullptr ? fonts(edit.font_id) : nullptr;
  if (edit.use_outlines && font != nullptr && !font->glyphs.empty()) {
    metrics.outlines = true;
    metrics.font = font;
    metrics.em = static_cast<float>(font->emSquare());
    const float ascent_units =
        font->layout.present && font->layout.ascent > 0 ? static_cast<float>(font->layout.ascent)
                                                        : metrics.em * 0.8f;
    metrics.ascent_px = ascent_units * metrics.height_px / metrics.em;
    metrics.line_height_px = metrics.height_px * 1.2f;
    return metrics;
  }
#if REFLASH_HAVE_FREETYPE
  const bool system_font =
      !options.force_builtin_device_font &&
      (deviceFontMode() == DeviceFontMode::System || wide);
  if (system_font &&
      faceCache().faceFor(static_cast<int>(std::lround(metrics.height_px)), wide) != nullptr) {
    metrics.freetype = true;
    metrics.ascent_px = metrics.height_px * 0.8f;
    metrics.line_height_px = metrics.height_px * 1.3f;
    return metrics;
  }
#else
  (void)options;
#endif
  metrics.cell_px = tinyCellPixels(metrics.height_px);
  metrics.ascent_px = static_cast<float>(metrics.cell_px * 5);
  metrics.line_height_px = static_cast<float>(metrics.cell_px * 7);
  return metrics;
}

/// One laid-out character: its glyph plus the formatting it was drawn with.
struct StyledChar {
  std::uint32_t code{0};
  Rgba8 colour{0, 0, 0, 255};
  bool bold{false};
  bool italic{false};
  std::uint16_t style{0};
  HtmlAlign align{HtmlAlign::Left};
};

/// Splits styled characters into lines, honouring explicit newlines (multiline)
/// and wrapping at spaces or, failing that, between characters.
std::vector<std::vector<StyledChar>> layoutLines(const std::vector<StyledChar>& chars,
                                                 const std::vector<TextMetrics>& styles,
                                                 float available_px, bool word_wrap,
                                                 bool multiline) {
  std::vector<std::vector<StyledChar>> lines;
  std::vector<StyledChar> current;
  float width = 0.0f;
  std::size_t last_space = std::string::npos;

  const auto advance_of = [&styles](const StyledChar& styled) {
    return styles[styled.style].advanceFor(styled.code);
  };

  const auto push_line = [&] {
    lines.push_back(current);
    current.clear();
    width = 0.0f;
    last_space = std::string::npos;
  };

  for (const auto& styled : chars) {
    if (styled.code == '\r') {
      continue;
    }
    if (styled.code == '\n') {
      if (multiline) {
        push_line();
      } else {
        break;
      }
      continue;
    }
    const float advance = advance_of(styled);
    if (word_wrap && !current.empty() && width + advance > available_px) {
      if (last_space != std::string::npos) {
        // Re-flow the tail of the line that followed the last space.
        std::vector<StyledChar> tail(current.begin() + static_cast<std::ptrdiff_t>(last_space) + 1,
                                     current.end());
        current.resize(last_space);
        push_line();
        current = std::move(tail);
        width = 0.0f;
        for (const auto& tail_char : current) {
          width += advance_of(tail_char);
        }
      } else {
        push_line();
      }
    }
    if (styled.code == ' ') {
      last_space = current.size();
    }
    current.push_back(styled);
    width += advance;
  }
  lines.push_back(current);
  return lines;
}

float lineWidth(const std::vector<StyledChar>& line, const std::vector<TextMetrics>& styles) {
  float width = 0.0f;
  for (const auto& styled : line) {
    width += styles[styled.style].advanceFor(styled.code);
  }
  return width;
}

/// Turns plain text into a single style-0 run.
std::vector<StyledChar> plainChars(std::string_view body, Rgba8 colour) {
  std::vector<StyledChar> chars;
  for (const std::uint32_t code : decodeUtf8(body)) {
    StyledChar styled;
    styled.code = code;
    styled.colour = colour;
    chars.push_back(styled);
  }
  return chars;
}

/// A body laid out with per-run styles: `styles[0]` is the field's own metrics.
struct StyledBody {
  std::vector<TextMetrics> styles;
  std::vector<StyledChar> chars;
};

/// Maps HTML runs onto styled characters. A `<font size>` run gets its own
/// metrics so its glyphs advance and sit on the shared baseline correctly.
StyledBody layoutHtml(const std::vector<HtmlRun>& runs, const swf::EditTextDefinition& edit,
                      const FontLookup& fonts, const TextRenderOptions& options, bool wide) {
  StyledBody body;
  const TextMetrics base = metricsFor(edit, fonts, options, wide);
  body.styles.push_back(base);

  for (const auto& run : runs) {
    std::uint16_t style_index = 0;
    if (run.size_px > 0.0f) {
      TextMetrics sized = base;
      sized.height_px = run.size_px * options.scale;
      sized.cell_px = tinyCellPixels(sized.height_px);
      sized.ascent_px = sized.outlines || sized.freetype ? sized.height_px * 0.8f
                                                         : static_cast<float>(sized.cell_px * 5);
      sized.line_height_px = sized.height_px * 1.3f;
      body.styles.push_back(sized);
      style_index = static_cast<std::uint16_t>(body.styles.size() - 1);
    }
    if (run.line_break && !body.chars.empty()) {
      StyledChar newline;
      newline.code = '\n';
      newline.colour = run.color;
      newline.style = style_index;
      newline.align = run.align;
      body.chars.push_back(newline);
    }
    for (const std::uint32_t code : decodeUtf8(run.text)) {
      StyledChar styled;
      styled.code = code;
      styled.colour = run.color;
      styled.bold = run.bold;
      styled.italic = run.italic;
      styled.style = style_index;
      styled.align = run.align;
      body.chars.push_back(styled);
    }
  }
  return body;
}

}  // namespace

namespace {
DeviceFontMode& deviceFontModeStorage() {
  static DeviceFontMode mode = DeviceFontMode::Builtin;
  return mode;
}
}  // namespace

void setDeviceFontMode(DeviceFontMode mode) { deviceFontModeStorage() = mode; }

DeviceFontMode deviceFontMode() { return deviceFontModeStorage(); }

bool deviceFontHasFreetype() {
#if REFLASH_HAVE_FREETYPE
  return faceCache().usable;
#else
  return false;
#endif
}

namespace {

/// Style state while walking the HTML tag stream.
struct HtmlStyle {
  Rgba8 color{0, 0, 0, 255};
  bool bold{false};
  bool italic{false};
  bool underline{false};
  float size_px{0.0f};
  HtmlAlign align{HtmlAlign::Left};
};

bool equalsIgnoreCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  const auto lower = [](char ch) {
    return static_cast<char>((ch >= 'A' && ch <= 'Z') ? ch - 'A' + 'a' : ch);
  };
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (lower(a[i]) != lower(b[i])) {
      return false;
    }
  }
  return true;
}

std::string_view trimSpaces(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\n')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\n')) {
    text.remove_suffix(1);
  }
  return text;
}

/// Reads the value of `name` from a tag's attribute text, unquoted.
std::optional<std::string_view> attribute(std::string_view attributes, std::string_view name) {
  std::size_t pos = 0;
  while (pos < attributes.size()) {
    while (pos < attributes.size() && (attributes[pos] == ' ' || attributes[pos] == '\t')) {
      ++pos;
    }
    const std::size_t key_start = pos;
    while (pos < attributes.size() && attributes[pos] != '=' && attributes[pos] != ' ' &&
           attributes[pos] != '\t') {
      ++pos;
    }
    const std::string_view key = attributes.substr(key_start, pos - key_start);
    if (pos >= attributes.size() || attributes[pos] != '=') {
      continue;
    }
    ++pos;
    std::string_view value;
    if (pos < attributes.size() && (attributes[pos] == '"' || attributes[pos] == '\'')) {
      const char quote = attributes[pos++];
      const std::size_t value_start = pos;
      while (pos < attributes.size() && attributes[pos] != quote) {
        ++pos;
      }
      value = attributes.substr(value_start, pos - value_start);
      if (pos < attributes.size()) {
        ++pos;
      }
    } else {
      const std::size_t value_start = pos;
      while (pos < attributes.size() && attributes[pos] != ' ' && attributes[pos] != '\t') {
        ++pos;
      }
      value = attributes.substr(value_start, pos - value_start);
    }
    if (equalsIgnoreCase(key, name)) {
      return value;
    }
  }
  return std::nullopt;
}

/// Parses "#RRGGBB", "#RGB" or one of the colour names Flash understands.
std::optional<Rgba8> parseHtmlColor(std::string_view value) {
  value = trimSpaces(value);
  if (value.empty()) {
    return std::nullopt;
  }
  const auto hex_value = [](char ch) -> int {
    if (ch >= '0' && ch <= '9') {
      return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
      return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
      return ch - 'A' + 10;
    }
    return -1;
  };
  if (value.front() == '#') {
    value.remove_prefix(1);
    if (value.size() == 6 || value.size() == 3) {
      const std::size_t digits = value.size() == 6 ? 2 : 1;
      std::uint8_t channels[3] = {0, 0, 0};
      for (std::size_t i = 0; i < 3; ++i) {
        int channel = 0;
        for (std::size_t d = 0; d < digits; ++d) {
          const int nibble = hex_value(value[i * digits + d]);
          if (nibble < 0) {
            return std::nullopt;
          }
          channel = channel * 16 + nibble;
        }
        channels[i] = static_cast<std::uint8_t>(digits == 2 ? channel : channel * 17);
      }
      return Rgba8{channels[0], channels[1], channels[2], 255};
    }
    return std::nullopt;
  }
  struct Named {
    std::string_view name;
    Rgba8 color;
  };
  static constexpr Named kNames[] = {
      {"black", {0, 0, 0, 255}},        {"white", {255, 255, 255, 255}},
      {"red", {255, 0, 0, 255}},        {"green", {0, 128, 0, 255}},
      {"blue", {0, 0, 255, 255}},       {"yellow", {255, 255, 0, 255}},
      {"gray", {128, 128, 128, 255}},   {"grey", {128, 128, 128, 255}},
      {"silver", {192, 192, 192, 255}}, {"orange", {255, 165, 0, 255}},
      {"purple", {128, 0, 128, 255}},   {"navy", {0, 0, 128, 255}},
  };
  for (const auto& named : kNames) {
    if (equalsIgnoreCase(named.name, value)) {
      return named.color;
    }
  }
  return std::nullopt;
}

/// Appends the UTF-8 encoding of `code_point` to `out`.
void appendUtf8(std::string& out, std::uint32_t code_point) {
  if (code_point < 0x80) {
    out.push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800) {
    out.push_back(static_cast<char>(0xC0u | (code_point >> 6)));
    out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
  } else {
    out.push_back(static_cast<char>(0xE0u | (code_point >> 12)));
    out.push_back(static_cast<char>(0x80u | ((code_point >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
  }
}

/// Decodes one entity at `pos` (which points at '&'); advances `pos` past it.
/// Returns an empty string when the '&' does not start a known entity.
std::string decodeEntity(std::string_view html, std::size_t& pos) {
  const std::size_t semicolon = html.find(';', pos);
  if (semicolon == std::string_view::npos || semicolon - pos > 10) {
    return {};
  }
  const std::string_view body = html.substr(pos + 1, semicolon - pos - 1);
  const std::size_t next = semicolon + 1;
  const auto accept = [&pos, next](std::string text) {
    pos = next;
    return text;
  };
  if (equalsIgnoreCase(body, "amp")) {
    return accept("&");
  }
  if (equalsIgnoreCase(body, "lt")) {
    return accept("<");
  }
  if (equalsIgnoreCase(body, "gt")) {
    return accept(">");
  }
  if (equalsIgnoreCase(body, "quot")) {
    return accept("\"");
  }
  if (equalsIgnoreCase(body, "apos")) {
    return accept("'");
  }
  if (equalsIgnoreCase(body, "nbsp")) {
    return accept(" ");
  }
  if (!body.empty() && body.front() == '#') {
    const bool hex = body.size() > 1 && (body[1] == 'x' || body[1] == 'X');
    const std::size_t start = hex ? 2 : 1;
    if (start >= body.size()) {
      return {};
    }
    std::uint32_t code = 0;
    for (std::size_t i = start; i < body.size(); ++i) {
      const char ch = body[i];
      int digit = -1;
      if (ch >= '0' && ch <= '9') {
        digit = ch - '0';
      } else if (hex && ch >= 'a' && ch <= 'f') {
        digit = ch - 'a' + 10;
      } else if (hex && ch >= 'A' && ch <= 'F') {
        digit = ch - 'A' + 10;
      }
      if (digit < 0) {
        return {};
      }
      code = code * (hex ? 16u : 10u) + static_cast<std::uint32_t>(digit);
      if (code > 0x10FFFFu) {
        return {};
      }
    }
    std::string out;
    appendUtf8(out, code);
    return accept(std::move(out));
  }
  return {};
}

}  // namespace

std::vector<HtmlRun> parseHtmlText(std::string_view html, Rgba8 base_color) {
  std::vector<HtmlRun> runs;
  std::vector<HtmlStyle> stack;
  stack.push_back(HtmlStyle{base_color, false, false, false, 0.0f, HtmlAlign::Left});

  std::string pending;
  bool pending_break = false;

  const auto flush = [&] {
    // Nothing to emit until some text has accumulated; a pending break stays
    // armed and is attached to the next run that does have text.
    if (pending.empty()) {
      return;
    }
    const HtmlStyle& style = stack.back();
    HtmlRun run;
    run.text = pending;
    run.color = style.color;
    run.bold = style.bold;
    run.italic = style.italic;
    run.underline = style.underline;
    run.size_px = style.size_px;
    run.align = style.align;
    run.line_break = pending_break;
    runs.push_back(std::move(run));
    pending.clear();
    pending_break = false;
  };

  std::size_t pos = 0;
  while (pos < html.size()) {
    const char ch = html[pos];
    if (ch == '<') {
      if (html.compare(pos, 4, "<!--") == 0) {
        const std::size_t end = html.find("-->", pos + 4);
        pos = end == std::string_view::npos ? html.size() : end + 3;
        continue;
      }
      const std::size_t close = html.find('>', pos);
      if (close == std::string_view::npos) {
        // An unterminated tag is literal text, not a tag.
        pending.push_back(ch);
        ++pos;
        continue;
      }
      std::string_view tag = trimSpaces(html.substr(pos + 1, close - pos - 1));
      pos = close + 1;
      const bool closing = !tag.empty() && tag.front() == '/';
      if (closing) {
        tag.remove_prefix(1);
        tag = trimSpaces(tag);
      }
      const std::size_t name_end = tag.find_first_of(" \t/");
      const std::string_view name = tag.substr(0, name_end);
      const std::string_view attributes =
          name_end == std::string_view::npos ? std::string_view{} : tag.substr(name_end);

      if (equalsIgnoreCase(name, "br")) {
        flush();
        pending_break = true;
        continue;
      }
      if (equalsIgnoreCase(name, "p")) {
        flush();
        pending_break = !runs.empty();
        if (!closing) {
          HtmlStyle paragraph = stack.back();
          if (const auto align = attribute(attributes, "align")) {
            if (equalsIgnoreCase(*align, "center")) {
              paragraph.align = HtmlAlign::Center;
            } else if (equalsIgnoreCase(*align, "right")) {
              paragraph.align = HtmlAlign::Right;
            } else {
              paragraph.align = HtmlAlign::Left;
            }
          }
          stack.push_back(paragraph);
        } else if (stack.size() > 1) {
          stack.pop_back();
        }
        continue;
      }
      if (closing) {
        // Text inside the element must be emitted with the style still active.
        flush();
        if (stack.size() > 1) {
          stack.pop_back();
        }
        continue;
      }
      if (equalsIgnoreCase(name, "b") || equalsIgnoreCase(name, "i") ||
          equalsIgnoreCase(name, "u") || equalsIgnoreCase(name, "font")) {
        flush();
        HtmlStyle style = stack.back();
        if (equalsIgnoreCase(name, "b")) {
          style.bold = true;
        } else if (equalsIgnoreCase(name, "i")) {
          style.italic = true;
        } else if (equalsIgnoreCase(name, "u")) {
          style.underline = true;
        } else {
          if (const auto color = attribute(attributes, "color")) {
            if (const auto parsed = parseHtmlColor(*color)) {
              style.color = *parsed;
            }
          }
          if (const auto size = attribute(attributes, "size")) {
            try {
              const float points = std::stof(std::string{trimSpaces(*size)});
              if (points > 0.0f && points <= 512.0f) {
                style.size_px = points;
              }
            } catch (const std::exception&) {
              // A malformed size keeps the inherited one.
            }
          }
        }
        stack.push_back(style);
        continue;
      }
      // Unknown tags (span, a, li, ...) are formatting-neutral.
      continue;
    }
    if (ch == '&') {
      std::size_t entity_pos = pos;
      std::string decoded = decodeEntity(html, entity_pos);
      if (!decoded.empty()) {
        pending += decoded;
        pos = entity_pos;
        continue;
      }
    }
    pending.push_back(ch);
    ++pos;
  }
  flush();
  if (runs.empty()) {
    HtmlRun run;
    run.text = std::string{html};
    run.color = base_color;
    runs.push_back(std::move(run));
  }
  return runs;
}


std::optional<TextRenderResult> renderText(const swf::TextDefinition& text,
                                           const FontLookup& fonts,
                                           const TextRenderOptions& options) {
  if (!(options.scale > 0.0f)) {
    return std::nullopt;
  }
  const swf::Rect bounds = text.bounds;
  const float px_per_twip = options.scale / swf::kTwipsPerPixel;

  // Ink may overrun the authored box (tight bounds, fonts without a layout
  // table), so lay the glyphs out first and grow the surface to fit them.
  struct PlacedGlyph {
    std::size_t raster{0};
    int x{0};
    int y{0};
  };
  std::vector<RasterResult> rasters;
  std::vector<PlacedGlyph> placed;
  int min_x = 0;
  int min_y = 0;
  int max_x =
      std::max(1, static_cast<int>(std::ceil(static_cast<float>(bounds.width()) * px_per_twip)));
  int max_y =
      std::max(1, static_cast<int>(std::ceil(static_cast<float>(bounds.height()) * px_per_twip)));

  // DefineText places glyph runs in text space and maps that space into the
  // parent with TextMatrix; TextBounds is already expressed after that matrix.
  const swf::Matrix& text_matrix = text.text_matrix;
  const float matrix_scale = std::hypot(text_matrix.scale_x, text_matrix.rotate_skew1);
  const auto to_parent = [&text_matrix](float x, float y) {
    return std::array<float, 2>{text_matrix.scale_x * x + text_matrix.rotate_skew0 * y +
                                    text_matrix.translate_x,
                                text_matrix.rotate_skew1 * x + text_matrix.scale_y * y +
                                    text_matrix.translate_y};
  };

  for (const auto& run : text.runs) {
    const swf::Font* font = fonts != nullptr ? fonts(run.font_id) : nullptr;
    if (font == nullptr || run.text_height == 0) {
      continue;
    }
    const float em = static_cast<float>(font->emSquare());
    const float glyph_scale = (static_cast<float>(run.text_height) / em) * options.scale *
                              (matrix_scale > 0.0f ? matrix_scale : 1.0f);
    const float units_to_px = glyph_scale / swf::kTwipsPerPixel;
    float pen_twips = static_cast<float>(run.x_offset);
    // y_offset positions the baseline: glyph outlines extend above it.
    const auto baseline =
        to_parent(static_cast<float>(run.x_offset), static_cast<float>(run.y_offset));
    const float baseline_px = (baseline[1] - static_cast<float>(bounds.ymin)) * px_per_twip;
    for (const auto& entry : run.glyphs) {
      if (entry.glyph_index < font->glyphs.size()) {
        auto raster = rasterizeGlyph(font->glyphs[entry.glyph_index], glyph_scale, run.color);
        if (raster && !raster->surface.empty()) {
          const float pen_px =
              (to_parent(pen_twips, static_cast<float>(run.y_offset))[0] -
               static_cast<float>(bounds.xmin)) *
              px_per_twip;
          const int x = static_cast<int>(std::lround(
              pen_px + static_cast<float>(raster->bounds.xmin) * units_to_px));
          const int y = static_cast<int>(std::lround(
              baseline_px + static_cast<float>(raster->bounds.ymin) * units_to_px));
          min_x = std::min(min_x, x);
          min_y = std::min(min_y, y);
          max_x = std::max(max_x, x + raster->surface.width());
          max_y = std::max(max_y, y + raster->surface.height());
          placed.push_back(PlacedGlyph{rasters.size(), x, y});
          rasters.push_back(std::move(*raster));
        }
      }
      pen_twips += static_cast<float>(entry.advance);
    }
  }

  TextRenderResult result;
  result.bounds = swf::Rect{bounds.xmin + static_cast<std::int32_t>(std::lround(
                                                 static_cast<float>(min_x) / px_per_twip)),
                            bounds.xmin + static_cast<std::int32_t>(std::lround(
                                                 static_cast<float>(max_x) / px_per_twip)),
                            bounds.ymin + static_cast<std::int32_t>(std::lround(
                                                 static_cast<float>(min_y) / px_per_twip)),
                            bounds.ymin + static_cast<std::int32_t>(std::lround(
                                                 static_cast<float>(max_y) / px_per_twip))};
  result.surface = Surface{std::max(1, max_x - min_x), std::max(1, max_y - min_y), kTransparent};
  for (const PlacedGlyph& glyph : placed) {
    const RasterResult& raster = rasters[glyph.raster];
    blitSurface(result.surface, raster.surface, glyph.x - min_x, glyph.y - min_y);
  }
  return result;
}

std::optional<TextRenderResult> renderEditText(const swf::EditTextDefinition& edit,
                                               std::string_view body, const FontLookup& fonts,
                                               const TextRenderOptions& options) {
  if (!(options.scale > 0.0f)) {
    return std::nullopt;
  }
  const swf::Rect bounds = edit.bounds;
  const float px_per_twip = options.scale / swf::kTwipsPerPixel;
  const int width = std::max(
      1, static_cast<int>(std::ceil(static_cast<float>(bounds.width()) * px_per_twip)));
  const int height = std::max(
      1, static_cast<int>(std::ceil(static_cast<float>(bounds.height()) * px_per_twip)));

  TextRenderResult result;
  result.bounds = bounds;
  result.surface = Surface{width, height, kTransparent};

  const Rgba8 base_colour{edit.text_color.r, edit.text_color.g, edit.text_color.b,
                          edit.text_color.a};

  // Device-font bodies with non-ASCII text need a CJK face: the built-in 3x5
  // font only covers printable ASCII.
  const bool wide = needsWideChars(body);

  // HTML fields carry markup; everything else is drawn verbatim.
  StyledBody styled;
  if (edit.html) {
    styled = layoutHtml(parseHtmlText(body, base_colour), edit, fonts, options, wide);
  } else {
    styled.styles.push_back(metricsFor(edit, fonts, options, wide));
    styled.chars = plainChars(body, base_colour);
  }
  if (styled.styles.empty()) {
    styled.styles.push_back(metricsFor(edit, fonts, options, wide));
  }

  const float left = (static_cast<float>(edit.left_margin) + static_cast<float>(edit.indent)) *
                     px_per_twip;
  const float right = static_cast<float>(edit.right_margin) * px_per_twip;
  const float available = std::max(1.0f, static_cast<float>(width) - left - right);

  const std::vector<std::vector<StyledChar>> lines =
      layoutLines(styled.chars, styled.styles, available, edit.word_wrap, edit.multiline);

  float line_top = 0.0f;
  for (const auto& line : lines) {
    // Mixed sizes share a baseline: the tallest run on the line sets it.
    float ascent = 0.0f;
    float line_height = 0.0f;
    for (const auto& styled_char : line) {
      const TextMetrics& metrics = styled.styles[styled_char.style];
      ascent = std::max(ascent, metrics.ascent_px);
      line_height = std::max(line_height, metrics.line_height_px);
    }
    if (line_height <= 0.0f) {
      line_height = styled.styles[0].line_height_px;
    }
    // A line takes its alignment from its first run; plain fields fall back to
    // the definition's own alignment.
    HtmlAlign align = HtmlAlign::Left;
    if (edit.html) {
      align = line.empty() ? HtmlAlign::Left : line.front().align;
    } else if (edit.align == swf::TextAlign::Center) {
      align = HtmlAlign::Center;
    } else if (edit.align == swf::TextAlign::Right) {
      align = HtmlAlign::Right;
    }
    const float line_width = lineWidth(line, styled.styles);
    float pen = left;
    if (align == HtmlAlign::Center) {
      pen = left + (available - line_width) / 2.0f;
    } else if (align == HtmlAlign::Right) {
      pen = left + available - line_width;
    }
    const float baseline = line_top + ascent;
    for (const auto& styled_char : line) {
      const TextMetrics& metrics = styled.styles[styled_char.style];
      metrics.draw(result.surface, styled_char.code, pen, baseline, styled_char.colour,
                   styled_char.bold, styled_char.italic);
      pen += metrics.advanceFor(styled_char.code);
    }
    line_top += line_height;
    if (line_top > static_cast<float>(height)) {
      break;
    }
  }
  return result;
}

std::int32_t measureEditText(const swf::EditTextDefinition& edit, std::string_view body,
                             const FontLookup& fonts) {
  TextRenderOptions options;
  const Rgba8 base_colour{edit.text_color.r, edit.text_color.g, edit.text_color.b,
                          edit.text_color.a};
  const bool wide = needsWideChars(body);
  StyledBody styled;
  if (edit.html) {
    styled = layoutHtml(parseHtmlText(body, base_colour), edit, fonts, options, wide);
  } else {
    styled.styles.push_back(metricsFor(edit, fonts, options, wide));
    styled.chars = plainChars(body, base_colour);
  }
  float widest = 0.0f;
  for (const auto& line : layoutLines(styled.chars, styled.styles, 1.0e9f, false, true)) {
    widest = std::max(widest, lineWidth(line, styled.styles));
  }
  // Pixels back to twips at the 1:1 device scale.
  return static_cast<std::int32_t>(std::lround(widest * swf::kTwipsPerPixel));
}

}  // namespace reflash
