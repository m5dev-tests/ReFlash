#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "swf/shape.h"
#include "swf/tags.h"
#include "swf/types.h"

namespace swf {

/// CXFORM / CXFORMWITHALPHA resolved into unitless factors.
///
/// Multiply terms are 8.8 fixed point (256 == 1.0) and add terms are signed
/// colour steps (0..255 scale), matching the record's own arithmetic.
struct Cxform {
  bool has_multiply{false};
  bool has_add{false};
  bool has_alpha{false};
  float mul_r{1.0f};
  float mul_g{1.0f};
  float mul_b{1.0f};
  float mul_a{1.0f};
  float add_r{0.0f};
  float add_g{0.0f};
  float add_b{0.0f};
  float add_a{0.0f};

  friend bool operator==(const Cxform&, const Cxform&) = default;
};

/// A parsed PlaceObject (tag 4), PlaceObject2 (26) or PlaceObject3 (70).
///
/// Flags are kept individually so callers can tell "field absent" from
/// "field present with a default value".
struct PlaceObjectTag {
  bool has_move{false};
  bool has_character{false};
  bool has_matrix{false};
  bool has_color_transform{false};
  bool has_ratio{false};
  bool has_name{false};
  bool has_clip_depth{false};
  bool has_clip_actions{false};
  bool has_blend_mode{false};
  bool has_filter_list{false};
  bool has_cache_as_bitmap{false};
  bool has_visible{false};
  bool has_background_color{false};
  bool has_class_name{false};
  bool has_image{false};

  std::uint16_t depth{0};
  std::uint16_t character_id{0};
  Matrix matrix{};
  Cxform color_transform{};
  std::uint16_t ratio{0};
  std::string name;
  std::uint16_t clip_depth{0};
  std::string class_name;
  /// Raw SWF blend-mode code: 0/1 normal, 2 layer, 3 multiply, ... 14 hardlight.
  std::uint8_t blend_mode{0};
  bool cache_as_bitmap{false};
  bool visible{true};
  Rgba background_color{};
};

/// RemoveObject (tag 5) carries a character id, RemoveObject2 (28) does not.
struct RemoveObjectTag {
  std::uint16_t depth{0};
  std::uint16_t character_id{0};
};

/// One timeline control operation inside a frame.
enum class ControlOpKind : std::uint8_t { Place, Remove };

struct ControlOp {
  ControlOpKind kind{ControlOpKind::Place};
  PlaceObjectTag place{};
  RemoveObjectTag remove{};
};

/// The control operations that belong to one frame, in tag order.
struct TimelineFrame {
  std::vector<ControlOp> ops;

  bool empty() const noexcept { return ops.empty(); }
};

struct FrameLabelTag {
  std::string name;
  bool named_anchor{false};
};

/// A parsed DefineSprite (tag 39): its own timeline plus nested definitions.
struct SpriteDefinition {
  std::uint16_t sprite_id{0};
  std::uint16_t frame_count{0};
  std::vector<TimelineFrame> frames;
  /// Label to 1-based frame number.
  std::vector<std::pair<std::string, std::uint16_t>> frame_labels;
};

struct ExportAsset {
  std::uint16_t character_id{0};
  std::string name;
};

struct SymbolClassEntry {
  std::uint16_t character_id{0};
  std::string class_name;
};

/// Parses the payload of a SetBackgroundColor tag (RGB).
std::optional<Rgba> parseSetBackgroundColor(std::span<const std::uint8_t> payload,
                                            Diagnostic* diagnostic = nullptr);

/// Parses PlaceObject/PlaceObject2/PlaceObject3 payloads. Nullopt for other tags.
std::optional<PlaceObjectTag> parsePlaceObject(TagCode code, std::span<const std::uint8_t> payload,
                                               Diagnostic* diagnostic = nullptr);

/// Parses RemoveObject/RemoveObject2 payloads. Nullopt for other tags.
std::optional<RemoveObjectTag> parseRemoveObject(TagCode code,
                                                 std::span<const std::uint8_t> payload,
                                                 Diagnostic* diagnostic = nullptr);

/// Parses a DefineSprite payload, walking its nested control tags.
std::optional<SpriteDefinition> parseDefineSprite(std::span<const std::uint8_t> payload,
                                                  Diagnostic* diagnostic = nullptr);

std::optional<FrameLabelTag> parseFrameLabel(std::span<const std::uint8_t> payload,
                                             Diagnostic* diagnostic = nullptr);

std::optional<std::vector<ExportAsset>> parseExportAssets(std::span<const std::uint8_t> payload,
                                                          Diagnostic* diagnostic = nullptr);

std::optional<std::vector<SymbolClassEntry>> parseSymbolClass(
    std::span<const std::uint8_t> payload, Diagnostic* diagnostic = nullptr);

/// True for tags that only control the display list (valid inside a sprite).
bool isControlTag(TagCode code) noexcept;

}  // namespace swf
