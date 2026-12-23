#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "render/surface.h"
#include "swf/text_tags.h"
#include "swf/types.h"

namespace reflash {

/// Resolves a font character id to the parsed font, or nullptr when the movie
/// has no such font (dynamic text then falls back to a device font).
using FontLookup = std::function<const swf::Font*(std::uint16_t font_id)>;

struct TextRenderOptions {
  /// Stage pixels per SWF pixel (1.0 = 20 twips per pixel).
  float scale{1.0f};
  /// Force the built-in pixel font instead of FreeType/system fonts, so tests
  /// and headless runs stay deterministic.
  bool force_builtin_device_font{false};
};

/// A rendered block of text: premultiplied pixels plus the twip-space bounds
/// they cover, so the display list can place it exactly like a shape.
struct TextRenderResult {
  Surface surface;
  swf::Rect bounds{};
};

/// Alignment of an HTML `<p>` block.
enum class HtmlAlign : std::uint8_t { Left, Right, Center };

/// One formatted span produced by parseHtmlText.
///
/// `size_px` is the `<font size="...">` value in pixels (0 means "inherit the
/// field's own font height"); `line_break` marks a `<br>` or `<p>` boundary
/// that starts a new line before this run.
struct HtmlRun {
  std::string text;
  Rgba8 color{0, 0, 0, 255};
  bool bold{false};
  bool italic{false};
  bool underline{false};
  float size_px{0.0f};
  HtmlAlign align{HtmlAlign::Left};
  bool line_break{false};
};

/// Parses the Flash HTML subset used by `DefineEditText`/`htmlText`:
///
///   <p align=...>, <br>, <b>, <i>, <u>, <font color=... size=...>,
///   <span>/<a href=...> (stripped), comments, and the entities
///   &amp; &lt; &gt; &quot; &apos; &nbsp; &#NNN; &#xNN;
///
/// Unknown tags are dropped, unbalanced close tags are ignored, and a stray
/// '<' that never closes is kept as literal text. `base_color` seeds the run
/// colour so tags only override what they name.
std::vector<HtmlRun> parseHtmlText(std::string_view html, Rgba8 base_color);

/// Lays out and rasterizes a DefineText / DefineText2 definition: each run is
/// drawn with its own font, colour and text height, advancing by the record's
/// own glyph advances.
std::optional<TextRenderResult> renderText(const swf::TextDefinition& text,
                                           const FontLookup& fonts,
                                           const TextRenderOptions& options);

/// Lays out and rasterizes a dynamic text body for a DefineEditText field.
///
/// Embedded fonts (useOutlines with a resolvable font id) are drawn with their
/// own outlines; otherwise the built-in pixel font is used, which keeps output
/// identical across machines without system fonts.
std::optional<TextRenderResult> renderEditText(const swf::EditTextDefinition& edit,
                                               std::string_view body, const FontLookup& fonts,
                                               const TextRenderOptions& options);

/// Width of `body` in twips for a single line, as `renderEditText` would lay it
/// out. Useful for auto-sized fields.
std::int32_t measureEditText(const swf::EditTextDefinition& edit, std::string_view body,
                             const FontLookup& fonts);

/// True when FreeType support was compiled in (used only as a quality upgrade
/// for device text; the built-in font is always available).
bool deviceFontHasFreetype();

/// Device-font backend for dynamic text that has no embedded outlines.
enum class DeviceFontMode {
  /// Deterministic 3x5 pixel font; the default so output never depends on the
  /// fonts installed on the machine.
  Builtin,
  /// FreeType with a discovered system font, when available.
  System,
};

/// Process-wide default used by `EditTextObject`. The player turns system fonts
/// on; tests keep the built-in font.
void setDeviceFontMode(DeviceFontMode mode);
DeviceFontMode deviceFontMode();

}  // namespace reflash
