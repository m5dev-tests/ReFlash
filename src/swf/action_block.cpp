#include "swf/action_block.h"

#include <string>

#include "swf/inflate.h"

namespace swf {

namespace {

constexpr std::uint8_t kCompressedBlockMarker = 0x88;

}  // namespace

std::vector<std::uint8_t> decodeActionBlock(std::span<const std::uint8_t> payload) {
  if (payload.size() > 1 && payload.front() == kCompressedBlockMarker) {
    std::string error;
    // Action blocks are small; four times the compressed size is a generous
    // pre-allocation and the buffer grows past it when needed.
    auto inflated = inflateZlib(payload.subspan(1), payload.size() * 4, error);
    if (inflated && !inflated->empty()) {
      return std::move(*inflated);
    }
  }
  return {payload.begin(), payload.end()};
}

}  // namespace swf
