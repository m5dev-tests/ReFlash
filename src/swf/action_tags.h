#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "swf/action_types.h"
#include "swf/display_tags.h"
#include "swf/tags.h"
#include "swf/types.h"

namespace swf {

/// Parses the CLIPACTIONS field of PlaceObject2/PlaceObject3. `consumed`
/// receives the number of bytes read (0 when there are no records).
std::optional<std::vector<ClipActionRecord>> parseClipActions(
    std::span<const std::uint8_t> payload, std::size_t& consumed,
    Diagnostic* diagnostic = nullptr);

/// Parses DefineButton (7). Nullopt for other tags.
std::optional<ButtonDefinition> parseDefineButton(std::span<const std::uint8_t> payload,
                                                  Diagnostic* diagnostic = nullptr);

/// Parses DefineButton2 (34). Nullopt for other tags.
std::optional<ButtonDefinition> parseDefineButton2(std::span<const std::uint8_t> payload,
                                                   Diagnostic* diagnostic = nullptr);

}  // namespace swf
