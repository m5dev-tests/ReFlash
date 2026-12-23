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

/// Clip event flags (SWF 6+ CLIPACTIONS, low word).
enum ClipEvent : std::uint16_t {
  ClipEventKeyUp = 0x0001,
  ClipEventKeyDown = 0x0002,
  ClipEventMouseUp = 0x0004,
  ClipEventMouseDown = 0x0008,
  ClipEventMouseMove = 0x0010,
  ClipEventUnload = 0x0020,
  ClipEventEnterFrame = 0x0040,
  ClipEventLoad = 0x0080,
  ClipEventDragOver = 0x0100,
  ClipEventRollOut = 0x0200,
  ClipEventRollOver = 0x0400,
  ClipEventReleaseOutside = 0x0800,
  ClipEventRelease = 0x1000,
  ClipEventPress = 0x2000,
  ClipEventInitialize = 0x4000,
  ClipEventData = 0x8000,
};

/// One CLIPACTIONRECORD: the events it fires on plus its action block.
struct ClipActionRecord {
  std::uint16_t events{0};
  /// Present when a key event flag is set.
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
  ButtonOverDownToOutDown = 0x0008,
  ButtonOverDownToOverUp = 0x0010,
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
