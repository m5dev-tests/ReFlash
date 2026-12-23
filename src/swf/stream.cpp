#include "swf/stream.h"

#include <algorithm>
#include <cstring>

namespace swf {
namespace {

std::uint32_t loadLe(std::span<const std::uint8_t> bytes) {
  std::uint32_t value = 0;
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    value |= static_cast<std::uint32_t>(bytes[i]) << (8 * i);
  }
  return value;
}

}  // namespace

// --- ByteReader -------------------------------------------------------------

std::optional<std::uint8_t> ByteReader::u8() {
  if (remaining() < 1) {
    return std::nullopt;
  }
  return data_[pos_++];
}

std::optional<std::uint16_t> ByteReader::u16() {
  if (remaining() < 2) {
    return std::nullopt;
  }
  const auto value = static_cast<std::uint16_t>(loadLe(data_.subspan(pos_, 2)));
  pos_ += 2;
  return value;
}

std::optional<std::uint32_t> ByteReader::u32() {
  if (remaining() < 4) {
    return std::nullopt;
  }
  const auto value = loadLe(data_.subspan(pos_, 4));
  pos_ += 4;
  return value;
}

std::optional<std::int16_t> ByteReader::i16() {
  const auto raw = u16();
  if (!raw) {
    return std::nullopt;
  }
  return static_cast<std::int16_t>(*raw);
}

std::optional<std::int32_t> ByteReader::i32() {
  const auto raw = u32();
  if (!raw) {
    return std::nullopt;
  }
  return static_cast<std::int32_t>(*raw);
}

std::optional<float> ByteReader::fixed8() {
  const auto raw = i16();
  if (!raw) {
    return std::nullopt;
  }
  return static_cast<float>(*raw) / 256.0f;
}

std::optional<float> ByteReader::fixed16() {
  const auto raw = i32();
  if (!raw) {
    return std::nullopt;
  }
  return static_cast<float>(*raw) / 65536.0f;
}

std::optional<std::string_view> ByteReader::cstring() {
  const auto tail = rest();
  const auto* begin = reinterpret_cast<const char*>(tail.data());
  const auto* end = static_cast<const char*>(std::memchr(begin, '\0', tail.size()));
  if (end == nullptr) {
    return std::nullopt;
  }
  const auto length = static_cast<std::size_t>(end - begin);
  pos_ += length + 1;
  return std::string_view{begin, length};
}

std::optional<std::span<const std::uint8_t>> ByteReader::subspan(std::size_t count) {
  if (remaining() < count) {
    return std::nullopt;
  }
  const auto view = data_.subspan(pos_, count);
  pos_ += count;
  return view;
}

bool ByteReader::skip(std::size_t count) noexcept {
  if (remaining() < count) {
    return false;
  }
  pos_ += count;
  return true;
}

bool ByteReader::seek(std::size_t position) noexcept {
  if (position > data_.size()) {
    return false;
  }
  pos_ = position;
  return true;
}

// --- BitReader --------------------------------------------------------------

std::optional<std::uint32_t> BitReader::readUnsignedBits(unsigned count) {
  if (count > 32 || remainingBits() < count) {
    return std::nullopt;
  }
  std::uint32_t value = 0;
  for (unsigned i = 0; i < count; ++i) {
    const std::uint8_t byte = data_[bit_ / 8];
    const unsigned shift = 7 - static_cast<unsigned>(bit_ % 8);
    value = (value << 1) | ((byte >> shift) & 1u);
    ++bit_;
  }
  return value;
}

std::optional<std::int32_t> BitReader::readSignedBits(unsigned count) {
  if (count == 0) {
    return 0;
  }
  const auto raw = readUnsignedBits(count);
  if (!raw) {
    return std::nullopt;
  }
  if (count >= 32) {
    return static_cast<std::int32_t>(*raw);
  }
  const auto sign_bit = std::uint32_t{1} << (count - 1);
  if ((*raw & sign_bit) == 0) {
    return static_cast<std::int32_t>(*raw);
  }
  const auto extended = *raw | (~std::uint32_t{0} << count);
  return static_cast<std::int32_t>(extended);
}

std::optional<std::uint8_t> BitReader::readAlignedU8() {
  alignToByte();
  const auto value = readUnsignedBits(8);
  if (!value) {
    return std::nullopt;
  }
  return static_cast<std::uint8_t>(*value);
}

std::optional<std::uint16_t> BitReader::readAlignedU16() {
  alignToByte();
  const auto low = readUnsignedBits(8);
  const auto high = readUnsignedBits(8);
  if (!low || !high) {
    return std::nullopt;
  }
  return static_cast<std::uint16_t>(*low | (*high << 8));
}

std::optional<std::uint32_t> BitReader::readAlignedU32() {
  alignToByte();
  std::uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i) {
    const auto byte = readUnsignedBits(8);
    if (!byte) {
      return std::nullopt;
    }
    value |= *byte << (8 * i);
  }
  return value;
}

std::optional<Rect> BitReader::readRect() {
  const auto nbits = readUnsignedBits(5);
  if (!nbits) {
    return std::nullopt;
  }
  const auto field = static_cast<unsigned>(*nbits);
  const auto xmin = readSignedBits(field);
  const auto xmax = readSignedBits(field);
  const auto ymin = readSignedBits(field);
  const auto ymax = readSignedBits(field);
  if (!xmin || !xmax || !ymin || !ymax) {
    return std::nullopt;
  }
  // RECT records are byte aligned (SWF v19, "The RECT record").
  alignToByte();
  return Rect{*xmin, *xmax, *ymin, *ymax};
}

void BitReader::alignToByte() noexcept {
  if (bit_ % 8 != 0) {
    bit_ = std::min(data_.size() * 8, bit_ + (8 - bit_ % 8));
  }
}

void BitReader::seekBytes(std::size_t byte_offset) noexcept {
  bit_ = std::min(data_.size(), byte_offset) * 8;
}

}  // namespace swf
