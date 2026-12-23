#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "swf/tags.h"
#include "swf/types.h"

namespace swf {

enum class Compression : std::uint8_t { None, Zlib, Lzma };

std::string_view compressionName(Compression compression) noexcept;

struct Header {
  Compression compression{Compression::None};
  std::uint8_t version{0};
  /// FileLength field as stored in the file (uncompressed total size).
  std::uint32_t declared_file_length{0};
  /// Bytes after decompression, excluding the 8-byte file header.
  std::uint32_t body_size{0};
  Rect frame_size{};
  float frame_rate{0.0f};
  std::uint16_t frame_count{0};
};

/// An opened SWF file: decompressed body plus the parsed header.
class Reader {
 public:
  /// Parses an in-memory SWF (FWS, CWS or ZWS).
  static std::optional<Reader> open(std::span<const std::uint8_t> bytes,
                                    Diagnostic* diagnostic = nullptr);
  static std::optional<Reader> openFile(const std::filesystem::path& path,
                                        Diagnostic* diagnostic = nullptr);

  const Header& header() const noexcept { return header_; }

  /// Decompressed bytes after the 8-byte header (RECT onward).
  std::span<const std::uint8_t> body() const noexcept { return body_; }

  /// Tag stream: everything after FrameCount.
  std::span<const std::uint8_t> tagStream() const noexcept {
    return std::span<const std::uint8_t>{body_}.subspan(tag_offset_);
  }

  TagWalker walker() const noexcept { return TagWalker{tagStream()}; }

 private:
  Header header_{};
  std::vector<std::uint8_t> body_{};
  std::size_t tag_offset_{0};
};

}  // namespace swf
