#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "swf/types.h"

namespace swf {

/// Bounds-checked little-endian reader over a byte span.
///
/// Every accessor returns std::nullopt when the request would leave the
/// buffer; the reader position is then left untouched.
class ByteReader {
 public:
  ByteReader() = default;
  explicit ByteReader(std::span<const std::uint8_t> data) noexcept : data_(data) {}

  std::optional<std::uint8_t> u8();
  std::optional<std::uint16_t> u16();
  std::optional<std::uint32_t> u32();
  std::optional<std::int16_t> i16();
  std::optional<std::int32_t> i32();

  /// Signed 8.8 fixed point as a float.
  std::optional<float> fixed8();
  /// Signed 16.16 fixed point as a float.
  std::optional<float> fixed16();

  /// Null-terminated string; the terminator is consumed but not included.
  /// The view points into the buffer and lives as long as it does.
  std::optional<std::string_view> cstring();

  std::optional<std::span<const std::uint8_t>> subspan(std::size_t count);

  std::span<const std::uint8_t> rest() const noexcept { return data_.subspan(pos_); }

  bool skip(std::size_t count) noexcept;
  bool seek(std::size_t position) noexcept;

  std::size_t position() const noexcept { return pos_; }
  std::size_t size() const noexcept { return data_.size(); }
  std::size_t remaining() const noexcept { return data_.size() - pos_; }
  bool eof() const noexcept { return pos_ >= data_.size(); }

 private:
  std::span<const std::uint8_t> data_{};
  std::size_t pos_{0};
};

/// MSB-first bit reader with byte-aligned conveniences for style arrays.
///
/// Bit counts above 32 are rejected; zero-bit reads succeed without
/// consuming anything, which is how SWF encodes absent fields.
class BitReader {
 public:
  BitReader() = default;
  explicit BitReader(std::span<const std::uint8_t> data) noexcept : data_(data) {}

  std::optional<std::uint32_t> readUnsignedBits(unsigned count);
  /// Same as readUnsignedBits, sign-extended from `count` bits.
  std::optional<std::int32_t> readSignedBits(unsigned count);

  /// Align to the next byte boundary, then read a little-endian integer.
  std::optional<std::uint8_t> readAlignedU8();
  std::optional<std::uint16_t> readAlignedU16();
  std::optional<std::uint32_t> readAlignedU32();

  /// RECT: 5-bit NBits followed by four signed NBits-wide fields, in twips.
  std::optional<Rect> readRect();

  void alignToByte() noexcept;
  void seekBytes(std::size_t byte_offset) noexcept;

  std::size_t bitPosition() const noexcept { return bit_; }
  std::size_t bytePosition() const noexcept { return bit_ / 8; }
  std::size_t remainingBits() const noexcept { return data_.size() * 8 - bit_; }
  bool byteAligned() const noexcept { return bit_ % 8 == 0; }

 private:
  std::span<const std::uint8_t> data_{};
  std::size_t bit_{0};
};

}  // namespace swf
