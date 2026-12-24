#pragma once

// Data types shared by the tag parsers and the AVM1 runtime: action blocks,
// clip action records and button definitions. Kept separate from the parser
// header so display tags can carry clip actions without a cycle.

#include <cstdint>
#include <vector>

#include "swf/cxform.h"
#include "swf/shape.h"
#include "swf/types.h"

namespace swf {

/// A block of AVM1 bytecode, kept as bytes so the interpreter owns decoding.
using ActionCode = std::vector<std::uint8_t>;

/// Clip event flags as stored in a CLIPACTIONS record. SWF 5 uses the low 16
/// bits, SWF 6 widened the field to 32 bits and added the tail flags.
enum ClipEvent : std::uint32_t {
  ClipEventLoad = 1u << 0,
  ClipEventEnterFrame = 1u << 1,
  ClipEventUnload = 1u << 2,
  ClipEventMouseMove = 1u << 3,
  ClipEventMouseDown = 1u << 4,
  ClipEventMouseUp = 1u << 5,
  ClipEventKeyDown = 1u << 6,
  ClipEventKeyUp = 1u << 7,
  ClipEventData = 1u << 8,
  ClipEventInitialize = 1u << 9,
  ClipEventPress = 1u << 10,
  ClipEventRelease = 1u << 11,
  ClipEventReleaseOutside = 1u << 12,
  ClipEventRollOver = 1u << 13,
  ClipEventRollOut = 1u << 14,
  ClipEventDragOver = 1u << 15,
  ClipEventDragOut = 1u << 16,
  ClipEventKeyPress = 1u << 17,
  ClipEventConstruct = 1u << 18,
};

/// One CLIPACTIONRECORD: the events it fires on plus its action block.
struct ClipActionRecord {
  std::uint32_t events{0};
  /// Present when ClipEventKeyPress is set.
  std::uint32_t key_code{0};
  ActionCode actions;
};

/// BUTTONRECORD state bits.
enum ButtonState : std::uint8_t {
  ButtonStateUp = 0x01,
  ButtonStateOver = 0x02,
  ButtonStateDown = 0x04,
  ButtonStateHitTest = 0x08,
};

/// One BUTTONRECORD: which states show which character, and where.
struct ButtonRecord {
  std::uint8_t states{0};
  std::uint16_t character_id{0};
  std::uint16_t depth{0};
  Matrix matrix{};
  Cxform cxform{};
  bool has_cxform{false};
  bool has_blend_mode{false};
  std::uint8_t blend_mode{0};
};

/// BUTTONCONDACTION condition bits (low byte).
enum ButtonCondition : std::uint16_t {
  ButtonIdleToOverDown = 0x0001,
  ButtonOutDownToIdle = 0x0002,
  ButtonOutDownToOverDown = 0x0004,
  ButtonOverDownToOverUp = 0x0008,
  ButtonOverDownToOutDown = 0x0010,
  ButtonOverUpToOverDown = 0x0020,
  ButtonOverUpToIdle = 0x0040,
  ButtonIdleToOverUp = 0x0080,
  ButtonKeyPress = 0x0100,
  ButtonOverDownToIdle = 0x0200,
};

/// One BUTTONCONDACTION: conditions plus the actions to run when they hold.
struct ButtonCondAction {
  std::uint16_t conditions{0};
  std::uint16_t key_code{0};
  ActionCode actions;
};

/// A parsed DefineButton (7) or DefineButton2 (34).
struct ButtonDefinition {
  std::uint16_t button_id{0};
  bool track_as_menu{false};
  std::vector<ButtonRecord> records;
  std::vector<ButtonCondAction> conditions;
  /// DefineButton (tag 7) stores its actions in a trailing DoAction block.
  ActionCode legacy_actions;
};

}  // namespace swf
