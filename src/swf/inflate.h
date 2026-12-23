#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace swf {

/// Inflates a zlib stream (RFC 1950). `hint` is the expected output size and
/// only pre-allocates; the buffer grows as needed. Returns nullopt and sets
/// `error` for truncated or corrupt input.
std::optional<std::vector<std::uint8_t>> inflateZlib(std::span<const std::uint8_t> input,
                                                     std::size_t hint, std::string& error);

}  // namespace swf
