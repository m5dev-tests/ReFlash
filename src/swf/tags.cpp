#include "swf/tags.h"

#include <algorithm>
#include <array>
#include <utility>

namespace swf {
namespace {

constexpr std::array<std::pair<TagCode, std::string_view>, 68> kTagNames{{
    {TagCode::End, "End"},
    {TagCode::ShowFrame, "ShowFrame"},
    {TagCode::DefineShape, "DefineShape"},
    {TagCode::FreeCharacter, "FreeCharacter"},
    {TagCode::PlaceObject, "PlaceObject"},
    {TagCode::RemoveObject, "RemoveObject"},
    {TagCode::DefineBits, "DefineBits"},
    {TagCode::DefineButton, "DefineButton"},
    {TagCode::JPEGTables, "JPEGTables"},
    {TagCode::SetBackgroundColor, "SetBackgroundColor"},
    {TagCode::DefineFont, "DefineFont"},
    {TagCode::DefineText, "DefineText"},
    {TagCode::DoAction, "DoAction"},
    {TagCode::DefineFontInfo, "DefineFontInfo"},
    {TagCode::DefineSound, "DefineSound"},
    {TagCode::StartSound, "StartSound"},
    {TagCode::DefineButtonSound, "DefineButtonSound"},
    {TagCode::SoundStreamHead, "SoundStreamHead"},
    {TagCode::SoundStreamBlock, "SoundStreamBlock"},
    {TagCode::DefineBitsLossless, "DefineBitsLossless"},
    {TagCode::DefineBitsJPEG2, "DefineBitsJPEG2"},
    {TagCode::DefineShape2, "DefineShape2"},
    {TagCode::DefineButtonCxform, "DefineButtonCxform"},
    {TagCode::Protect, "Protect"},
    {TagCode::PlaceObject2, "PlaceObject2"},
    {TagCode::RemoveObject2, "RemoveObject2"},
    {TagCode::DefineShape3, "DefineShape3"},
    {TagCode::DefineText2, "DefineText2"},
    {TagCode::DefineButton2, "DefineButton2"},
    {TagCode::DefineBitsJPEG3, "DefineBitsJPEG3"},
    {TagCode::DefineBitsLossless2, "DefineBitsLossless2"},
    {TagCode::DefineEditText, "DefineEditText"},
    {TagCode::DefineSprite, "DefineSprite"},
    {TagCode::FrameLabel, "FrameLabel"},
    {TagCode::SoundStreamHead2, "SoundStreamHead2"},
    {TagCode::DefineMorphShape, "DefineMorphShape"},
    {TagCode::DefineFont2, "DefineFont2"},
    {TagCode::ExportAssets, "ExportAssets"},
    {TagCode::ImportAssets, "ImportAssets"},
    {TagCode::EnableDebugger, "EnableDebugger"},
    {TagCode::DoInitAction, "DoInitAction"},
    {TagCode::DefineVideoStream, "DefineVideoStream"},
    {TagCode::VideoFrame, "VideoFrame"},
    {TagCode::DefineFontInfo2, "DefineFontInfo2"},
    {TagCode::EnableDebugger2, "EnableDebugger2"},
    {TagCode::ScriptLimits, "ScriptLimits"},
    {TagCode::SetTabIndex, "SetTabIndex"},
    {TagCode::FileAttributes, "FileAttributes"},
    {TagCode::PlaceObject3, "PlaceObject3"},
    {TagCode::ImportAssets2, "ImportAssets2"},
    {TagCode::DoABC, "DoABC"},
    {TagCode::DefineFontAlignZones, "DefineFontAlignZones"},
    {TagCode::CSMTextSettings, "CSMTextSettings"},
    {TagCode::DefineFont3, "DefineFont3"},
    {TagCode::SymbolClass, "SymbolClass"},
    {TagCode::Metadata, "Metadata"},
    {TagCode::DefineScalingGrid, "DefineScalingGrid"},
    {TagCode::DoABC2, "DoABC2"},
    {TagCode::DefineShape4, "DefineShape4"},
    {TagCode::DefineMorphShape2, "DefineMorphShape2"},
    {TagCode::DefineSceneAndFrameLabelData, "DefineSceneAndFrameLabelData"},
    {TagCode::DefineBinaryData, "DefineBinaryData"},
    {TagCode::DefineFontName, "DefineFontName"},
    {TagCode::StartSound2, "StartSound2"},
    {TagCode::DefineBitsJPEG4, "DefineBitsJPEG4"},
    {TagCode::DefineFont4, "DefineFont4"},
    {TagCode::EnableTelemetry, "EnableTelemetry"},
}};

}  // namespace

std::string_view tagName(TagCode code) noexcept {
  for (const auto& [id, name] : kTagNames) {
    if (id == code) {
      return name;
    }
  }
  return "Unknown";
}

bool isKnownTagCode(TagCode code) noexcept {
  for (const auto& [id, name] : kTagNames) {
    (void)name;
    if (id == code) {
      return true;
    }
  }
  return false;
}

bool isDefineShape(TagCode code) noexcept {
  return code == TagCode::DefineShape || code == TagCode::DefineShape2 ||
         code == TagCode::DefineShape3 || code == TagCode::DefineShape4;
}

std::optional<TagHeader> TagWalker::fail(std::string_view message) {
  failed_ = true;
  diagnostic_ = Diagnostic{std::string{message}, pos_};
  return std::nullopt;
}

std::optional<TagHeader> TagWalker::next() {
  if (failed_ || finished_) {
    return std::nullopt;
  }
  if (pos_ >= data_.size()) {
    finished_ = true;
    return std::nullopt;
  }
  // A lone trailing byte cannot hold even a short tag header.
  if (data_.size() - pos_ < 2) {
    return fail("trailing byte where a tag header was expected");
  }

  const std::size_t start = pos_;
  const auto raw_code = static_cast<std::uint16_t>(
      data_[pos_] | (static_cast<std::uint16_t>(data_[pos_ + 1]) << 8));
  std::uint32_t length = raw_code & 0x3Fu;
  pos_ += 2;

  if (length == 0x3F) {
    if (data_.size() - pos_ < 4) {
      return fail("truncated long tag header");
    }
    length = static_cast<std::uint32_t>(data_[pos_]) |
             (static_cast<std::uint32_t>(data_[pos_ + 1]) << 8) |
             (static_cast<std::uint32_t>(data_[pos_ + 2]) << 16) |
             (static_cast<std::uint32_t>(data_[pos_ + 3]) << 24);
    pos_ += 4;
  }

  const TagCode code = static_cast<TagCode>(raw_code >> 6);
  if (code == TagCode::End) {
    // The End tag has an empty payload; anything else is malformed.
    if (length != 0) {
      return fail("End tag with a non-zero length");
    }
    finished_ = true;
    return TagHeader{code, 0, start, pos_};
  }

  if (data_.size() - pos_ < length) {
    return fail("tag payload extends past the end of the stream");
  }

  const TagHeader header{code, length, start, pos_};
  pos_ += length;
  return header;
}

std::span<const std::uint8_t> TagWalker::payload(const TagHeader& header) const noexcept {
  if (header.data_offset > data_.size()) {
    return {};
  }
  const std::size_t available = data_.size() - header.data_offset;
  return data_.subspan(header.data_offset, std::min<std::size_t>(header.length, available));
}

std::optional<std::vector<TagHeader>> collectTags(std::span<const std::uint8_t> tag_stream,
                                                  Diagnostic* diagnostic) {
  TagWalker walker{tag_stream};
  std::vector<TagHeader> tags;
  while (const auto tag = walker.next()) {
    tags.push_back(*tag);
  }
  if (walker.failed()) {
    if (diagnostic != nullptr) {
      *diagnostic = walker.diagnostic();
    }
    return std::nullopt;
  }
  return tags;
}

}  // namespace swf
