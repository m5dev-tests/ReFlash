#include "render/text.h"

#include <algorithm>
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
/// a 3-bit column mask (bit 0 = leftmost pixel). Lowercase folds to uppercase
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

std::string_view tinyGlyph(char ch) {
  unsigned code = static_cast<unsigned char>(ch);
  if (code >= 'a' && code <= 'z') {
    code -= 'a' - 'A';
  }
  if (code < 32 || code > 96) {
    return kUnknownGlyph;
  }
  return kTinyGlyphs[code - 32];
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
std::string findSystemFont() {
  static const std::string path = [] {
    static const char* const candidates[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/System/Library/Fonts/Helvetica.ttc",
    };
    for (const char* candidate : candidates) {
      std::error_code error;
      if (std::filesystem::exists(candidate, error) && !error) {
        return std::string{candidate};
      }
    }
    return std::string{};
  }();
  return path;
}

/// One FreeType face per pixel size, reused across frames.
struct FaceCache {
  FT_Library library{nullptr};
  FT_Face face{nullptr};
  int pixel_size{0};
  bool initialised{false};
  bool usable{false};

  FaceCache() {
    initialised = FT_Init_FreeType(&library) == 0;
    usable = initialised && !findSystemFont().empty();
  }

  ~FaceCache() {
    if (face != nullptr) {
      FT_Done_Face(face);
    }
    if (initialised) {
      FT_Done_FreeType(library);
    }
  }

  FT_Face faceFor(int pixels) {
    if (!usable || pixels <= 0) {
      return nullptr;
    }
    if (face != nullptr && pixel_size == pixels) {
      return face;
    }
    if (face != nullptr) {
      FT_Done_Face(face);
      face = nullptr;
    }
    if (FT_New_Face(library, findSystemFont().c_str(), 0, &face) != 0) {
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
    return face;
  }
};

FaceCache& faceCache() {
  static FaceCache cache;
  return cache;
}
#endif

/// Everything needed to measure and draw one text body, whichever font backend
/// is in use. Measuring and drawing share it so wrapping matches the pixels.
struct TextMetrics {
  bool outlines{false};
  bool freetype{false};
  const swf::Font* font{nullptr};
  float em{1024.0f};
  std::uint16_t height_twips{240};
  float height_px{12.0f};
  int cell_px{2};
  float line_height_px{14.0f};
  float ascent_px{10.0f};

  /// Advance after `ch`, in pixels.
  float advanceFor(char ch) const {
    if (freetype) {
      return height_px * 0.6f;
    }
    if (outlines && font != nullptr) {
      const auto glyph = font->glyphForCode(static_cast<unsigned char>(ch));
      const auto advance = glyph ? font->advanceFor(*glyph) : font->advanceFor(0);
      return static_cast<float>(advance) * height_px / em;
    }
    return static_cast<float>(cell_px * 4);
  }

  /// Draws `ch` with its pen at `pen_px` and baseline at `baseline_px`.
  void draw(Surface& target, char ch, float pen_px, float baseline_px, Rgba8 colour) const;
};

void TextMetrics::draw(Surface& target, char ch, float pen_px, float baseline_px,
                       Rgba8 colour) const {
#if REFLASH_HAVE_FREETYPE
  if (freetype) {
    FT_Face face = faceCache().faceFor(static_cast<int>(std::lround(height_px)));
    if (face != nullptr && FT_Load_Char(face, static_cast<FT_ULong>(static_cast<unsigned char>(ch)),
                                        FT_LOAD_RENDER) == 0) {
      const FT_GlyphSlot slot = face->glyph;
      const int left = static_cast<int>(std::lround(pen_px)) + slot->bitmap_left;
      const int top = static_cast<int>(std::lround(baseline_px)) - slot->bitmap_top;
      for (unsigned row = 0; row < slot->bitmap.rows; ++row) {
        for (unsigned column = 0; column < slot->bitmap.width; ++column) {
          const unsigned coverage = slot->bitmap.buffer[row * slot->bitmap.pitch + column];
          if (coverage == 0) {
            continue;
          }
          Rgba8 pixel = colour;
          pixel.a = static_cast<std::uint8_t>((static_cast<unsigned>(colour.a) * coverage) / 255u);
          target.blendPixel(left + static_cast<int>(column), top + static_cast<int>(row), pixel);
        }
      }
      return;
    }
    // A failed face falls through to the built-in font below.
  }
#endif
  if (outlines && font != nullptr) {
    const auto glyph = font->glyphForCode(static_cast<unsigned char>(ch));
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
    blitSurface(target, raster->surface,
                static_cast<int>(std::lround(pen_px + static_cast<float>(raster->bounds.xmin) *
                                                           units_to_px)),
                static_cast<int>(std::lround(baseline_px + static_cast<float>(raster->bounds.ymin) *
                                                              units_to_px)));
    return;
  }

  // Built-in 3x5 pixel font: 5 rows of cells sitting on the baseline.
  const std::string_view glyph = tinyGlyph(ch);
  const int left = static_cast<int>(std::lround(pen_px));
  const int top = static_cast<int>(std::lround(baseline_px)) - cell_px * 5;
  for (int row = 0; row < 5; ++row) {
    const unsigned mask = static_cast<unsigned>(glyph[static_cast<std::size_t>(row)] - '0');
    for (int column = 0; column < 3; ++column) {
      if ((mask & (1u << column)) == 0) {
        continue;
      }
      for (int y = 0; y < cell_px; ++y) {
        for (int x = 0; x < cell_px; ++x) {
          target.blendPixel(left + column * cell_px + x, top + row * cell_px + y, colour);
        }
      }
    }
  }
}

/// Builds the metrics for `edit`, choosing embedded outlines, FreeType or the
/// built-in font in that order of preference.
TextMetrics metricsFor(const swf::EditTextDefinition& edit, const FontLookup& fonts,
                       const TextRenderOptions& options) {
  TextMetrics metrics;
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
  if (!options.force_builtin_device_font && deviceFontMode() == DeviceFontMode::System &&
      faceCache().faceFor(
          static_cast<int>(std::lround(metrics.height_px))) != nullptr) {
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

/// Splits `body` into lines, honouring explicit newlines (multiline) and
/// wrapping at spaces or, failing that, between characters.
std::vector<std::vector<char>> layoutLines(std::string_view body, const TextMetrics& metrics,
                                           float available_px, bool word_wrap, bool multiline) {
  std::vector<std::vector<char>> lines;
  std::vector<char> current;
  float width = 0.0f;
  std::size_t last_space = std::string::npos;

  const auto push_line = [&] {
    lines.push_back(current);
    current.clear();
    width = 0.0f;
    last_space = std::string::npos;
  };

  for (const char ch : body) {
    if (ch == '\r') {
      continue;
    }
    if (ch == '\n') {
      if (multiline) {
        push_line();
      } else {
        break;
      }
      continue;
    }
    const float advance = metrics.advanceFor(ch);
    if (word_wrap && !current.empty() && width + advance > available_px) {
      if (last_space != std::string::npos) {
        // Re-flow the tail of the line that followed the last space.
        std::vector<char> tail(current.begin() + static_cast<std::ptrdiff_t>(last_space) + 1,
                               current.end());
        current.resize(last_space);
        push_line();
        current = std::move(tail);
        width = 0.0f;
        for (const char tail_ch : current) {
          width += metrics.advanceFor(tail_ch);
        }
      } else {
        push_line();
      }
    }
    if (ch == ' ') {
      last_space = current.size();
    }
    current.push_back(ch);
    width += advance;
  }
  lines.push_back(current);
  return lines;
}

float lineWidth(const std::vector<char>& line, const TextMetrics& metrics) {
  float width = 0.0f;
  for (const char ch : line) {
    width += metrics.advanceFor(ch);
  }
  return width;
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

std::optional<TextRenderResult> renderText(const swf::TextDefinition& text,
                                           const FontLookup& fonts,
                                           const TextRenderOptions& options) {
  if (!(options.scale > 0.0f)) {
    return std::nullopt;
  }
  const swf::Rect bounds = text.bounds;
  const float px_per_twip = options.scale / swf::kTwipsPerPixel;
  const int width = std::max(
      1, static_cast<int>(std::ceil(static_cast<float>(bounds.width()) * px_per_twip)));
  const int height = std::max(
      1, static_cast<int>(std::ceil(static_cast<float>(bounds.height()) * px_per_twip)));

  TextRenderResult result;
  result.bounds = bounds;
  result.surface = Surface{width, height, kTransparent};

  for (const auto& run : text.runs) {
    const swf::Font* font = fonts != nullptr ? fonts(run.font_id) : nullptr;
    if (font == nullptr) {
      continue;
    }
    const float glyph_scale =
        (static_cast<float>(run.text_height) / static_cast<float>(font->emSquare())) * options.scale;
    const float units_to_px = glyph_scale / swf::kTwipsPerPixel;
    float pen_twips = static_cast<float>(run.x_offset);
    const float baseline_px =
        (static_cast<float>(run.y_offset) - static_cast<float>(bounds.ymin)) * px_per_twip;
    for (const auto& entry : run.glyphs) {
      if (entry.glyph_index < font->glyphs.size() && run.text_height > 0) {
        const auto raster = rasterizeGlyph(font->glyphs[entry.glyph_index], glyph_scale, run.color);
        if (raster && !raster->surface.empty()) {
          const float pen_px =
              (pen_twips - static_cast<float>(bounds.xmin)) * px_per_twip;
          blitSurface(result.surface, raster->surface,
                      static_cast<int>(std::lround(pen_px + static_cast<float>(raster->bounds.xmin) *
                                                               units_to_px)),
                      static_cast<int>(std::lround(baseline_px +
                                                   static_cast<float>(raster->bounds.ymin) *
                                                       units_to_px)));
        }
      }
      pen_twips += static_cast<float>(entry.advance);
    }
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

  const TextMetrics metrics = metricsFor(edit, fonts, options);
  const float left = (static_cast<float>(edit.left_margin) + static_cast<float>(edit.indent)) *
                     px_per_twip;
  const float right = static_cast<float>(edit.right_margin) * px_per_twip;
  const float available = std::max(1.0f, static_cast<float>(width) - left - right);

  const std::vector<std::vector<char>> lines =
      layoutLines(body, metrics, available, edit.word_wrap, edit.multiline);
  const Rgba8 colour{edit.text_color.r, edit.text_color.g, edit.text_color.b, edit.text_color.a};

  float line_top = 0.0f;
  for (const auto& line : lines) {
    const float line_width = lineWidth(line, metrics);
    float pen = left;
    if (edit.align == swf::TextAlign::Center) {
      pen = left + (available - line_width) / 2.0f;
    } else if (edit.align == swf::TextAlign::Right) {
      pen = left + available - line_width;
    }
    const float baseline = line_top + metrics.ascent_px;
    for (const char ch : line) {
      metrics.draw(result.surface, ch, pen, baseline, colour);
      pen += metrics.advanceFor(ch);
    }
    line_top += metrics.line_height_px;
    if (line_top > static_cast<float>(height)) {
      break;
    }
  }
  return result;
}

std::int32_t measureEditText(const swf::EditTextDefinition& edit, std::string_view body,
                             const FontLookup& fonts) {
  TextRenderOptions options;
  const TextMetrics metrics = metricsFor(edit, fonts, options);
  float widest = 0.0f;
  for (const auto& line : layoutLines(body, metrics, 1.0e9f, false, true)) {
    widest = std::max(widest, lineWidth(line, metrics));
  }
  // Pixels back to twips at the 1:1 device scale.
  return static_cast<std::int32_t>(
      std::lround(widest * swf::kTwipsPerPixel));
}

}  // namespace reflash
