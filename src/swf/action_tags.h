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

/// Parses the CLIPACTIONS field of PlaceObject2/PlaceObject3. `swf_version`
/// selects the SWF 5 (UI16 flags) or SWF 6+ (UI32 flags) layout; 0 means
/// "assume 6 or later". `consumed` receives the number of bytes read.
std::optional<std::vector<ClipActionRecord>> parseClipActions(
    std::span<const std::uint8_t> payload, std::uint8_t swf_version, std::size_t& consumed,
    Diagnostic* diagnostic = nullptr);

/// Parses DefineButton (7). Nullopt for other tags.
std::optional<ButtonDefinition> parseDefineButton(std::span<const std::uint8_t> payload,
                                                  Diagnostic* diagnostic = nullptr);

/// Parses DefineButton2 (34). Nullopt for other tags.
std::optional<ButtonDefinition> parseDefineButton2(std::span<const std::uint8_t> payload,
                                                   Diagnostic* diagnostic = nullptr);

}  // namespace swf
