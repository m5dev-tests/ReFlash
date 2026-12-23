#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "swf/types.h"

namespace swf {

/// SWF tag IDs (SWF File Format Specification v19, chapter 2).
enum class TagCode : std::uint16_t {
  End = 0,
  ShowFrame = 1,
  DefineShape = 2,
  FreeCharacter = 3,
  PlaceObject = 4,
  RemoveObject = 5,
  DefineBits = 6,
  DefineButton = 7,
  JPEGTables = 8,
  SetBackgroundColor = 9,
  DefineFont = 10,
  DefineText = 11,
  DoAction = 12,
  DefineFontInfo = 13,
  DefineSound = 14,
  StartSound = 15,
  DefineButtonSound = 17,
  SoundStreamHead = 18,
  SoundStreamBlock = 19,
  DefineBitsLossless = 20,
  DefineBitsJPEG2 = 21,
  DefineShape2 = 22,
  DefineButtonCxform = 23,
  Protect = 24,
  PlaceObject2 = 26,
  RemoveObject2 = 28,
  DefineShape3 = 32,
  DefineText2 = 33,
  DefineButton2 = 34,
  DefineBitsJPEG3 = 35,
  DefineBitsLossless2 = 36,
  DefineEditText = 37,
  DefineSprite = 39,
  FrameLabel = 43,
  SoundStreamHead2 = 45,
  DefineMorphShape = 46,
  DefineFont2 = 48,
  ExportAssets = 56,
  ImportAssets = 57,
  EnableDebugger = 58,
  DoInitAction = 59,
  DefineVideoStream = 60,
  VideoFrame = 61,
  DefineFontInfo2 = 62,
  EnableDebugger2 = 64,
  ScriptLimits = 65,
  SetTabIndex = 66,
  FileAttributes = 69,
  PlaceObject3 = 70,
  ImportAssets2 = 71,
  DoABC = 72,
  DefineFontAlignZones = 73,
  CSMTextSettings = 74,
  DefineFont3 = 75,
  SymbolClass = 76,
  Metadata = 77,
  DefineScalingGrid = 78,
  DoABC2 = 82,
  DefineShape4 = 83,
  DefineMorphShape2 = 84,
  DefineSceneAndFrameLabelData = 86,
  DefineBinaryData = 87,
  DefineFontName = 88,
  StartSound2 = 89,
  DefineBitsJPEG4 = 90,
  DefineFont4 = 91,
  EnableTelemetry = 93,
};

/// Tag name, or "Unknown" for codes outside the known set.
std::string_view tagName(TagCode code) noexcept;

bool isKnownTagCode(TagCode code) noexcept;

/// True for DefineShape, DefineShape2, DefineShape3 and DefineShape4.
bool isDefineShape(TagCode code) noexcept;

struct TagHeader {
  TagCode code{TagCode::End};
  /// Payload length in bytes.
  std::uint32_t length{0};
  /// Offset of the tag header within the tag stream.
  std::size_t offset{0};
  /// Offset of the payload within the tag stream (offset + 2 or + 6).
  std::size_t data_offset{0};
};

/// Iterates tag headers until End, EOF, or a malformed header.
///
/// next() yields the End tag too; after that it keeps returning nullopt. A
/// truncated or oversized header sets failed() and records a Diagnostic.
class TagWalker {
 public:
  explicit TagWalker(std::span<const std::uint8_t> tag_stream) noexcept : data_(tag_stream) {}

  std::optional<TagHeader> next();

  std::span<const std::uint8_t> payload(const TagHeader& header) const noexcept;

  bool finished() const noexcept { return finished_; }
  bool failed() const noexcept { return failed_; }
  const Diagnostic& diagnostic() const noexcept { return diagnostic_; }
  std::size_t position() const noexcept { return pos_; }

 private:
  std::optional<TagHeader> fail(std::string_view message);

  std::span<const std::uint8_t> data_{};
  std::size_t pos_{0};
  bool finished_{false};
  bool failed_{false};
  Diagnostic diagnostic_{};
};

/// Walks the whole tag stream, returning nullopt if any header is malformed.
std::optional<std::vector<TagHeader>> collectTags(std::span<const std::uint8_t> tag_stream,
                                                  Diagnostic* diagnostic = nullptr);

}  // namespace swf
