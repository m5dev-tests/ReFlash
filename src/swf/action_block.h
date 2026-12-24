#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace swf {

/// Decodes an action block.
///
/// SWF stores action blocks either raw or zlib-compressed, marking the latter
/// with a leading 0x88 byte. That byte is also the opcode of a ConstantPool
/// action, so the two cases are told apart by trying to inflate the tail: a
/// real pool fails the zlib header check and the block is kept as it is.
std::vector<std::uint8_t> decodeActionBlock(std::span<const std::uint8_t> payload);

}  // namespace swf
